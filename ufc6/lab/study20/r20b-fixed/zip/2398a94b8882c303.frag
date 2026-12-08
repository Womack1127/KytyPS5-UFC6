#version 460
// Hand-written native GLSL 460 replacement for 6-MRT G-buffer character/skin pixel shader 2398a94b8882c303
// (alpha-test, 4-slot procedural impact UV-ripple & POM wave heightfield, multi-layer PBR normal/albedo/sweat
// blending, hardware dFdxFine/dFdyFine Toksvig specular AA, cube/octahedral normal encoding, L2 SH diffuse
// irradiance, and 6-MRT G-buffer export).
// Replaces 17,530 SPIR-V instructions (6,678 bitcasts, 48 manual DPP shuffles, emulated subgroup exec masks)
// from spv_2398a94b8882c303_r867.spvasm with clean native FP32 GLSL preserving exact descriptor interface,
// SignedZeroInfNanPreserve 32, push-constant vsharp byte-base shifts, and RTZ FP16 / U16 MRT exports.
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_spirv_intrinsics : require

// Match translation float controls (spv_2398a94b8882c303_r867 line 18):
//   SignedZeroInfNanPreserve 32 (4461, cap 4466)
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4466], 4461, 32);

// GLSL.std.450 NMin (id 79) and NMax (id 80) for RDNA2 V_MIN_F32 / V_MAX_F32 NaN semantics.
spirv_instruction(set = "GLSL.std.450", id = 79) float nmin(float a, float b);
spirv_instruction(set = "GLSL.std.450", id = 80) float nmax(float a, float b);

// Exact descriptor & IO interface of spv_2398a94b8882c303_r867.spvasm.
layout(push_constant) uniform BufferResource { uint w[32]; } vsharp;
layout(set = 1, binding = 57, std430) readonly buffer Buf { uint d[]; } buffers[5];
layout(set = 1, binding = 113, scalar) uniform UBuf { uint d[16384]; } uniform_buffers[4];
layout(set = 1, binding = 60) uniform texture2D image_3[21];
layout(set = 1, binding = 61) uniform texture2DArray image_4[1];
layout(set = 1, binding = 106) uniform sampler samplers[3];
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

// Flush fp32 denorms to signed zero (matches RDNA2 fp32 denorm-flush before rcp/rsq/sqrt/log2).
float flushf(float x) {
	uint u = floatBitsToUint(x);
	return uintBitsToFloat((u & 0x7f800000u) == 0u ? (u & 0x80000000u) : u);
}

// Denorm-flushed 3D normalization (matches RDNA2 V_RSQ_F32 denorm flush).
vec3 norm3(vec3 v) {
	return v * inversesqrt(flushf(dot(v, v)));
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

float gmed3(float a, float b, float c) {
	return gmax(gmin(a, b), gmin(gmax(a, b), c));
}

// Clamp fp32 to [0, 1] with NaN -> 0.0 (matches .clamp modifier in spvasm).
float clamp01_nan0(float x) {
	return isnan(x) ? 0.0 : clamp(x, 0.0, 1.0);
}

// V_FRACT_F32 matching translator Fract clamped to <= 0.99999994.
float fract_f32(float x) {
	float f = fract(x);
	return (f > 0.99999994) ? 0.99999994 : f;
}

// V_SIN_F32 taking turns (cycles) matching translator Sin(fract(turns) * 2*pi).
float sin_turns(float turns) {
	float f = ((floatBitsToUint(turns) & 0x7fffffffu) == 0u) ? turns : fract(turns);
	return sin(f * 6.28318548);
}

// V_CVT_I32_F32 matching translator saturation/NaN handling.
int cvti(float x) {
	bool n = isnan(x);
	bool lo = x <= -2.14748365e+09;
	bool hi = x >= 2.14748365e+09;
	float t = n ? 0.0 : (hi ? 2.14748352e+09 : (lo ? -2.14748365e+09 : trunc(x)));
	int r = int(t);
	return n ? 0 : (lo ? int(0x80000000u) : (hi ? 0x7fffffff : r));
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

vec4 unpack_rtz_rgba(float r, float g, float b, float a) {
	vec2 rg = unpackHalf2x16(f32_to_f16_rtz_u16(r) | (f32_to_f16_rtz_u16(g) << 16u));
	vec2 ba = unpackHalf2x16(f32_to_f16_rtz_u16(b) | (f32_to_f16_rtz_u16(a) << 16u));
	return vec4(rg.x, rg.y, ba.x, ba.y);
}

// RDNA2 V_CUBESC_F32, V_CUBETC_F32, V_CUBEID_F32 (verified against spv L14479-14523, L16099-16117).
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

// Exact per-channel soft/hard tone curve helper (used at L2018-2130 for albedo tinting).
float tone_curve(float x, float tint, float bias) {
	if (0.5 >= x) {
		float w = clamp01_nan0(fma(2.0, x, bias));
		return fma(w, fma(2.0 * x, tint, -tint), tint);
	}
	return fma(1.0 - tint, fma(2.0, x, -2.0), 1.0);
}

// Descriptor for one procedural impact/ripple slot (exact SRT index table verified 1-to-1 against spvasm).
struct ImpactSlot {
	uint u_packed_center; // s10 from uniform_buffers[slot][0]
	float age;            // s11 from uniform_buffers[slot][1]
	// Flag block (s28..s30 / s32..s34)
	uint idx_enable;
	uint idx_use_mask;
	uint idx_target_region;
	// UV-mask weights (s32..s35 / s36..s39)
	uint idx_mask_a0, idx_mask_a1;
	uint idx_mask_b0, idx_mask_b1;
	// Ripple & wave params (10 live dwords from DWORDX16)
	uint idx_base_amp;
	uint idx_t_param;
	uint idx_freq_param;
	uint idx_slope_param;
	uint idx_dir_x, idx_dir_y, idx_dir_z;
	uint idx_dir_scale;
	uint idx_ext_x, idx_ext_y;
	// Noise / POM params (4dw + 8dw + 3dw)
	uint idx_noise_freq, idx_noise_amp, idx_dir_amp, idx_falloff_pow;
	uint idx_wave_freq, idx_ao_amp, idx_pom_depth, idx_norm_amp;
	uint idx_decay_pow, idx_radial_freq, idx_radial_clamp, idx_phase_scale;
	uint idx_origin_x, idx_origin_y, idx_origin_z;
};

struct ImpactOut {
	float mask;      // v10 / v35 / v38 / v42
	float rough_mod; // v20 / v30 / v31 / v34
	float tn_x;      // v33 / v36 / v39 / v45
	float tn_y;      // v32 / v37 / v40 / v46
};

// Shared procedural impact UV-ripple (Part A) + POM concentric wave heightfield (Part B).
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
	const float kEpsNle = uintBitsToFloat(0x34000000u); // S_BREV_B32(44) = 1.1920929e-7

	const vec3 bitang = cross(v_norm, v_tang); // (v12, v13, v10)
	const vec3 wave_dir = vec3(srt_f(sl.idx_dir_x), srt_f(sl.idx_dir_y), srt_f(sl.idx_dir_z));

	// --- Part A: UV ripple displacement (skipped if enable == 0 or age > 0.1524) ---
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
				const float kDispGain = uintBitsToFloat(0x4051f948u); // 3.28084

				float new_u = fma(disp_x, kDispGain, uv.x);
				float new_v = fma(disp_y, kDispGain, uv.y);
				uv.x = clamp01_nan0(gmax(center.x - ext_x, gmin(center.x + ext_x, new_u)));
				uv.y = clamp01_nan0(gmax(center.y - ext_y, gmin(center.y + ext_y, new_v)));
			}
		}
	}

	// --- Part B: POM concentric wave heightfield & normal perturbation ---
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
				const float noise_freq = srt_f(sl.idx_noise_freq);
				const float noise_amp  = srt_f(sl.idx_noise_amp);
				const float dir_amp    = srt_f(sl.idx_dir_amp);
				const float fall_pow   = srt_f(sl.idx_falloff_pow);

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

				// 3D sinusoidal position noise.
				float nf = 10.0 * noise_freq;
				float n_sum = sin_turns(0.159155 * (world_pos.x * nf))
				            + sin_turns(0.159155 * (world_pos.y * nf))
				            + sin_turns(0.159155 * (world_pos.z * nf));

				float dt_proj = dot(wave_dir, v_tang);
				float db_proj = dot(wave_dir, bitang);
				float d2 = dot(d_uv, d_uv);
				float p2 = dt_proj * dt_proj + db_proj * db_proj;
				float align = gmax(0.0, inversesqrt(flushf(d2 * p2)) * fma(db_proj, d_uv.y, d_uv.x * dt_proj));
				float dir_gain = fma(dir_amp, align, 1.0); // v10

				float phase_t = freq_param * fma(10.0 * n_sum, noise_amp, t_param);
				float decay_arg = 1.0 - gmin(1.0, (slope_param * (1.0 / flushf(uintBitsToFloat(0x3e9c0ebfu) * base_amp))) * phase_t);
				float decay_env = exp2(decay_pow * log2(flushf(decay_arg))); // v30
				float phase_off = phase_scale * phase_t; // v31

				float ndotv = dot(v_norm, view_dir);
				float steps_f = fma(-8.0, ndotv, 10.0); // 10 - 8*(N.V)
				int num_steps = cvti(steps_f);
				float d_layer = 1.0 / flushf(trunc(-steps_f)); // negative step size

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

				const float kRadFall = uintBitsToFloat(0xc1033bcdu); // -8.2020998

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

				// Clamp displaced UV to impact box & [0, 1].
				uv.x = clamp01_nan0(gmax(center.x - ext_x, gmin(center.x + ext_x, fin_uv.x + uv.x)));
				uv.y = clamp01_nan0(gmax(center.y - ext_y, gmin(center.y + ext_y, fin_uv.y + uv.y)));

				// Analytic wave normal perturbation & roughness/AO modulation at hit point.
				vec3 rel0 = world_pos - wave_center;
				vec3 rel_hit = (world_pos + fin_ws) - wave_center;
				vec3 dir0 = rel0 * inversesqrt(flushf(dot(rel0, rel0)));
				float dist_hit = sqrt(flushf(dot(rel_hit, rel_hit)));

				float r_ph_hit = gmin(radial_max, gmax(0.0, fma(radial_freq, -dist_hit, phase_off)));
				float r_env_hit = exp2(fall_pow * log2(flushf(gmax(0.0, fma(kRadFall, dist_hit, 1.0)))));
				float ang = uintBitsToFloat(0x40c90fdbu) * r_ph_hit; // 2*pi * r_ph_hit

				float s_slope = sin_turns(0.159155 * fma(wave_freq, ang, uintBitsToFloat(0x3fc90fdbu))); // cos
				float s_crest = sin_turns(0.159155 * (wave_freq * (-ang)));

				// Rotate v_norm around axis cross(v_norm, dir0) by s_slope.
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
	const float mip_bias = srt_f(208u);
	const vec2 uv_orig = in_param_7.xy;
	vec2 uv = uv_orig;

	// --- Alpha test / discard (L1-20) ---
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

	const vec3 cam_pos = vec3(srt_f(226u), srt_f(227u), srt_f(228u));
	vec3 to_cam = cam_pos - world_pos;
	const vec3 view_dir = to_cam * inversesqrt(flushf(dot(to_cam, to_cam)));

	// --- 4-slot procedural impact UV-ripple & POM waves (L22-1705) ---
	const uint ub0_base = ((vsharp.w[0] >> 0u) & 0xffu) >> 2u;
	const uint ub1_base = ((vsharp.w[0] >> 8u) & 0xffu) >> 2u;
	const uint ub2_base = ((vsharp.w[0] >> 16u) & 0xffu) >> 2u;
	const uint ub3_base = ((vsharp.w[0] >> 24u) & 0xffu) >> 2u;

	ImpactSlot sl0 = ImpactSlot(
		uniform_buffers[0].d[ub0_base], uintBitsToFloat(uniform_buffers[0].d[ub0_base + 1u]),
		209u, 210u, 211u,  212u, 213u, 214u, 215u,
		216u, 217u, 218u, 219u,  220u, 221u, 222u, 223u,  224u, 225u,
		229u, 230u, 231u, 232u,  233u, 234u, 235u, 236u,  237u, 238u, 239u, 240u,  241u, 242u, 243u
	);
	ImpactSlot sl1 = ImpactSlot(
		uniform_buffers[1].d[ub1_base], uintBitsToFloat(uniform_buffers[1].d[ub1_base + 1u]),
		244u, 245u, 246u,  257u, 258u, 259u, 260u,
		249u, 250u, 247u, 248u,  251u, 252u, 253u, 254u,  255u, 256u,
		261u, 262u, 263u, 264u,  265u, 266u, 267u, 268u,  269u, 270u, 271u, 272u,  273u, 274u, 275u
	);
	ImpactSlot sl2 = ImpactSlot(
		uniform_buffers[2].d[ub2_base], uintBitsToFloat(uniform_buffers[2].d[ub2_base + 1u]),
		276u, 277u, 278u,  289u, 290u, 291u, 292u,
		281u, 282u, 279u, 280u,  283u, 284u, 285u, 286u,  287u, 288u,
		293u, 294u, 295u, 296u,  300u, 301u, 302u, 303u,  304u, 305u, 306u, 307u,  297u, 298u, 299u
	);
	ImpactSlot sl3 = ImpactSlot(
		uniform_buffers[3].d[ub3_base], uintBitsToFloat(uniform_buffers[3].d[ub3_base + 1u]),
		308u, 309u, 310u,  321u, 322u, 323u, 324u,
		313u, 314u, 311u, 312u,  315u, 316u, 317u, 318u,  319u, 320u,
		293u, 294u, 295u, 296u,  328u, 329u, 330u, 331u,  332u, 333u, 334u, 335u,  325u, 326u, 327u
	);

	ImpactOut io0 = eval_impact_slot(sl0, uv, uv_orig, uv_mask, region_id, world_pos, v_norm, v_tang, view_dir, view_ts, true);
	ImpactOut io1 = eval_impact_slot(sl1, uv, uv_orig, uv_mask, region_id, world_pos, v_norm, v_tang, view_dir, view_ts, false);
	ImpactOut io2 = eval_impact_slot(sl2, uv, uv_orig, uv_mask, region_id, world_pos, v_norm, v_tang, view_dir, view_ts, false);
	ImpactOut io3 = eval_impact_slot(sl3, uv, uv_orig, uv_mask, region_id, world_pos, v_norm, v_tang, view_dir, view_ts, false);

	// --- Base & detail normal / mask sampling (L1706-1913) ---
	const vec2 uv_tile0 = vec2(srt_f(336u) * uv.x, srt_f(337u) * uv.y);
	const vec2 uv_tile1 = vec2(srt_f(338u) * uv.x, srt_f(339u) * uv.y);

	vec4 s_img1 = texture(sampler2D(image_3[1], samplers[0]), uv_tile0, mip_bias);
	vec4 s_img2 = texture(sampler2D(image_3[2], samplers[0]), uv_tile0, mip_bias);
	float s_img3 = texture(sampler2D(image_3[3], samplers[0]), uv, mip_bias).x;
	float s_img4 = texture(sampler2D(image_3[4], samplers[0]), uv, mip_bias).x;
	vec3 s_img5 = texture(sampler2D(image_3[5], samplers[0]), uv_tile1, mip_bias).xyz;
	vec4 s_img6 = texture(sampler2D(image_3[6], samplers[0]), uv_tile0, mip_bias);
	vec4 s_img7 = texture(sampler2D(image_3[7], samplers[0]), uv, mip_bias);

	// Combine 4-slot impact tangent-space normal perturbation.
	float m0 = clamp01_nan0(gmax(0.0, io0.mask));
	float m1 = clamp01_nan0(gmax(0.0, io1.mask));
	float m2 = clamp01_nan0(gmax(0.0, io2.mask));
	float m3 = clamp01_nan0(gmax(0.0, io3.mask));
	vec2 imp_tn = m0 * vec2(io0.tn_x, io0.tn_y)
	            + m1 * vec2(io1.tn_x, io1.tn_y)
	            + m2 * vec2(io2.tn_x, io2.tn_y)
	            + m3 * vec2(io3.tn_x, io3.tn_y);
	float imp_inv_len = inversesqrt(flushf(1.0 + dot(imp_tn, imp_tn)));

	// Array texture layer interpolation (image_4[0], driven by in_param_3.w * 5.0).
	float p3_w = in_param_3.w;
	float arr_pos = 5.0 * p3_w;
	float arr_l0 = floor(arr_pos);
	float arr_l1 = roundEven(arr_l0 - 1.0);
	float arr_frac = fract_f32(arr_pos);
	float arr_y0 = texture(sampler2DArray(image_4[0], samplers[0]), vec3(uv, arr_l0), mip_bias).y;
	float arr_y1 = texture(sampler2DArray(image_4[0], samplers[0]), vec3(uv, arr_l1), mip_bias).y;
	float arr_val = (0.0 < p3_w)
		? ((1.0 <= arr_pos) ? fma(arr_y0 - arr_y1, arr_frac, arr_y1) : fma(arr_frac, arr_y0 - 1.0, 1.0))
		: 1.0;

	// Reconstruct & RNM-blend base normals (image_3[1], image_3[2], image_3[5], image_3[6], image_3[7]).
	float p0_w = in_param_0.w;
	float p2_w = clamp01_nan0(gmax(0.0, in_param_2.w));

	vec2 n1_xy = vec2(fma(2.0, s_img1.x * s_img1.w, -1.0), fma(2.0, s_img1.y, -1.0));
	vec2 n2_xy = vec2(fma(2.0, s_img2.x * s_img2.w, -1.0), fma(2.0, s_img2.y, -1.0));
	float n1_z = sqrt(flushf(clamp01_nan0(1.0 - dot(n1_xy, n1_xy))));
	float n2_z = sqrt(flushf(clamp01_nan0(1.0 - dot(n2_xy, n2_xy))));

	vec3 n_base = norm3(vec3(
		fma(n2_xy.x - n1_xy.x, p0_w, n1_xy.x),
		fma(p0_w, n2_xy.y - n1_xy.y, n1_xy.y),
		fma(n2_z - n1_z, p0_w, n1_z)
	));

	vec2 n5_xy = fma(vec2(2.0), s_img5.xy, vec2(-1.0));
	float n5_z = sqrt(flushf(clamp01_nan0(1.0 - dot(n5_xy, n5_xy))));
	float det_str = (srt_f(340u) * s_img3) * gmin(1.0, s_img4);

	// Reoriented Normal Mapping (RNM) of detail normal onto n_base.
	vec3 t_rnm = vec3(n_base.xy, n_base.z + 1.0);
	vec3 u_rnm = vec3(-det_str * n5_xy, fma(det_str, n5_z - 1.0, 1.0));
	vec3 n_rnm = norm3(t_rnm * dot(t_rnm, u_rnm) - u_rnm * t_rnm.z);

	vec2 n6_xy = vec2(fma(2.0 * s_img6.w, s_img6.x, -1.0), fma(2.0, s_img6.y, -1.0));
	vec2 n7_xy = vec2(fma(2.0 * s_img7.w, s_img7.x, -1.0), fma(2.0, s_img7.y, -1.0));

	vec3 n_ts = norm3(vec3(
		fma(n6_xy.x, p2_w, fma(imp_tn.x, imp_inv_len, n_rnm.x)),
		fma(n6_xy.y, p2_w, fma(imp_tn.y, imp_inv_len, n_rnm.y)),
		n_rnm.z
	));

	// Blend toward image_3[7] normal driven by array mask (srt[341], srt[342]).
	float coat_n_blend = clamp01_nan0(fma(-gmin(1.0, arr_val), srt_f(342u), srt_f(342u)));
	float n7_scale = srt_f(341u) * (1.0 - arr_val);
	vec3 n_ts_final = vec3(
		fma(fma(n7_scale, n7_xy.x, -n_ts.x), coat_n_blend, n_ts.x),
		fma(fma(n7_scale, n7_xy.y, -n_ts.y), coat_n_blend, n_ts.y),
		fma(coat_n_blend, -n_ts.z, n_ts.z + coat_n_blend)
	);

	// TBN -> World normal (in_param_3/4/5.xyz).
	mat3 tbn = mat3(
		vec3(in_param_3.x, in_param_4.x, in_param_5.x),
		vec3(in_param_3.y, in_param_4.y, in_param_5.y),
		vec3(in_param_3.z, in_param_4.z, in_param_5.z)
	);
	vec3 N_world = norm3(tbn * n_ts_final);

	// Grazing-angle view normal clamp (L1895-1913).
	float ndv = dot(view_dir, N_world);
	if (!(ndv > 0.0)) {
		float n2 = dot(N_world, N_world);
		vec3 n_proj = N_world - ndv * view_dir;
		N_world = n_proj * inversesqrt(flushf(fma((1.0 / flushf(n2)) * (-ndv), ndv, 1.0)));
	}

	// --- Albedo, HSV color shift, sweat/blood/bruise tinting (L1914-2130) ---
	const vec2 uv_alb = vec2(srt_f(343u) * uv.x, srt_f(344u) * uv.y);
	vec3 s_img8  = texture(sampler2D(image_3[8],  samplers[1]), uv_alb, mip_bias).rgb;
	vec4 s_img9  = texture(sampler2D(image_3[9],  samplers[2]), uv_alb, mip_bias);
	vec3 s_img10 = texture(sampler2D(image_3[10], samplers[2]), uv_alb, mip_bias).rgb;
	vec3 s_img11 = texture(sampler2D(image_3[11], samplers[2]), uv, mip_bias).rgb;
	vec4 s_img12 = texture(sampler2D(image_3[12], samplers[0]), uv_orig, mip_bias);

	// RGB -> HSV saturation boost & hue reconstruction (L1928-1995).
	vec3 tint_sq = vec3(srt_f(345u), srt_f(346u), srt_f(347u));
	tint_sq *= tint_sq;
	vec3 rgb_src = tint_sq * (1.0 - s_img8.b) * uintBitsToFloat(0x3ee8ba2eu); // 0.45454547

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
		? clamp01_nan0(sat * (1.0 + srt_f(348u))) : 0.0;
	float hue_off = r_lt_gb ? (g_lt_b ? uintBitsToFloat(0x3f2aaaabu) : uintBitsToFloat(0xbeaaaaabu))
	                        : (g_lt_b ? -1.0 : 0.0);
	float hue = abs(fma(r_min_gb - gb_min, 1.0 / flushf(fma(6.0, chroma, uintBitsToFloat(0x3727c5acu))), hue_off));
	vec3 hsv_k = vec3(
		clamp01_nan0(abs(fma(6.0, hue, -3.0)) - 1.0),
		clamp01_nan0(2.0 - abs(6.0 * hue - 2.0)),
		clamp01_nan0(2.0 - abs(6.0 * hue - 4.0))
	);
	vec3 hsv_rgb = (hsv_k - 1.0) * (sat_boost * v_max) + v_max;

	float w_img8 = 1.0 - s_img8.r;
	float p1_w = in_param_1.w;
	float p4_w = in_param_4.w;
	float s_349 = srt_f(349u);
	float s_352 = srt_f(352u); // s4+16
	vec3 c_overlay = vec3(srt_f(350u), srt_f(351u), srt_f(353u));
	vec3 c_tint0   = vec3(srt_f(354u), srt_f(355u), srt_f(356u));
	float bias_tc  = srt_f(357u);
	vec3 c_tint1   = vec3(srt_f(359u), srt_f(360u), srt_f(361u));

	float mask_ov = gmax(
		srt_f(358u) * s_img12.g * clamp01_nan0(s_352 + s_img12.a - 1.0),
		s_img12.g * p4_w
	);

	// Base albedo blend (s_img9, s_img10, hsv_rgb, s_img11, c_overlay) -> alb_base (v10, v13, v17).
	vec3 alb_pre_ov;
	vec3 alb_base;
	for (int c = 0; c < 3; ++c) {
		float a9 = s_img9[c], a10 = s_img10[c];
		float mix0 = fma(s_img9.a, fma(s_349, fma(a10, a9, -a9), a9 - a10), a10);
		float mix1 = fma(w_img8, hsv_rgb[c] - mix0, mix0);
		alb_pre_ov[c] = mix1;
		float mix2 = fma(p1_w * mix1, s_img11[c] - 1.0, mix1);
		float oc = c_overlay[c];
		float ov = (0.5 > mix2) ? (2.0 * mix2 * (oc * oc))
		                        : fma(1.0 - oc * oc, fma(2.0, mix2, -2.0), 1.0);
		alb_base[c] = fma(mask_ov, ov - mix2, mix2);
	}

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

	// --- Animated sweat / wetness droplets & coat normal (L2131-2286) ---
	vec2 uv_sw0 = vec2(srt_f(362u) * uv.x, srt_f(363u) * uv.y);
	float time_s = srt_f(364u);
	vec2 s_img13 = texture(sampler2D(image_3[13], samplers[0]), uv_sw0, mip_bias).rg;
	vec3 s_img14 = texture(sampler2D(image_3[14], samplers[0]), uv_sw0, mip_bias).rgb;

	float sw_speed = srt_f(365u);
	float sw_t_u = fma(500.0, s_img13.r, time_s);
	float sw_t_v = fma(500.0, s_img13.g, time_s);
	float sw_off_u = fma(sw_speed, sw_t_u, fma(s_img13.r, 500.0, sin_turns(uintBitsToFloat(0xbe22f983u) * (sw_speed * sw_t_u))));
	float sw_off_v = fma(sw_speed, sw_t_v, fma(s_img13.g, 500.0, sin_turns(uintBitsToFloat(0xbe22f983u) * (sw_speed * sw_t_v))));

	vec2 uv_sw1 = vec2(fma(srt_f(366u), uv.x, -sw_off_u), fma(srt_f(367u), uv.y, -sw_off_v));
	float s_img15_a = texture(sampler2D(image_3[15], samplers[0]), uv_sw1, mip_bias).a;

	vec2 uv_sw2 = vec2(srt_f(370u) * uv.x, srt_f(371u) * uv.y);
	vec4 s_img16 = texture(sampler2D(image_3[16], samplers[0]), uv_sw2, mip_bias);

	float wet_lvl = gmin(s_352, s_img12.a);
	bool wet_mask_b = (s_352 >= (s_img12.b + uintBitsToFloat(0x3a83126fu)));
	bool wet_mask_r = (s_352 >= (s_img12.r + uintBitsToFloat(0x3a83126fu)));

	// Smoothstep masks for droplet & wetness streaks.
	float sw_hi0 = clamp01_nan0(4.0 * s_img13.r);
	float sw_lo0 = clamp01_nan0(sw_hi0 - srt_f(368u));
	float sw_r0 = (1.0 / flushf(1.0 - srt_f(369u))) * clamp01_nan0(wet_lvl - srt_f(369u));
	float sw_t0 = clamp01_nan0((1.0 / flushf(sw_hi0 - sw_lo0)) * (sw_r0 - sw_lo0));
	float sw_sm0 = wet_mask_b ? (sw_t0 * sw_t0 * fma(-2.0, sw_t0, 3.0)) : 0.0;

	float tang_up = clamp01_nan0(fma(v_tang.x, v_norm.z, v_norm.x * (-v_tang.z)));
	float drop_w = ((s_img14.b * s_img15_a) * sw_sm0) * tang_up; // v60

	float sw_lo1 = clamp01_nan0(s_img16.b - srt_f(372u));
	float sw_r1 = (1.0 / flushf(1.0 - srt_f(373u))) * clamp01_nan0(wet_lvl - srt_f(373u));
	float sw_t1 = clamp01_nan0((1.0 / flushf(s_img16.b - sw_lo1)) * (sw_r1 - sw_lo1));
	float sw_sm1 = wet_mask_r ? (sw_t1 * sw_t1 * fma(-2.0, sw_t1, 3.0)) : 0.0;

	float wet_pow = gmin(s_img12.a, exp2(srt_f(374u) * log2(flushf(abs(s_352)))));
	float wet_eff = fma(-wet_pow, coat_n_blend, wet_pow); // v63
	float coat_flat = srt_f(375u) * wet_eff;

	float streak_w = sw_sm1 * gmed3(1.0, -(fma(2.0, s_img16.a, -1.0)), 0.0); // v4
	float streak_n_w = gmin(1.0, s_img4) * streak_w; // v5 (note: v32 was gmin(1.0, s_img4)!)
	float drop_n_w = gmin(1.0, s_img4) * drop_w;

	vec3 n_coat_ts = vec3(
		fma(coat_flat, -n_ts_final.x, n_ts_final.x),
		fma(coat_flat, -n_ts_final.y, n_ts_final.y),
		fma(coat_flat, -n_ts_final.z, n_ts_final.z + coat_flat)
	);
	n_coat_ts.x = fma(fma(2.0, s_img16.r, -n_coat_ts.x) - 1.0, streak_n_w, n_coat_ts.x);
	n_coat_ts.y = fma(fma(2.0, s_img16.g, -n_coat_ts.y) - 1.0, streak_n_w, n_coat_ts.y);
	n_coat_ts.z = fma(streak_n_w, -n_coat_ts.z, n_coat_ts.z + streak_n_w);

	n_coat_ts.x = fma(fma(4.0, s_img14.r, -n_coat_ts.x) - 2.0, drop_n_w, n_coat_ts.x);
	n_coat_ts.y = fma(fma(4.0, s_img14.g, -n_coat_ts.y) - 2.0, drop_n_w, n_coat_ts.y);
	n_coat_ts.z = fma(2.0 - n_coat_ts.z, drop_n_w, n_coat_ts.z);

	vec3 N_coat = norm3(tbn * n_coat_ts);
	float ncdv = dot(view_dir, N_coat);
	if (!(ncdv > 0.0)) {
		N_coat = fma(vec3(-2.0), view_dir * ncdv, N_coat);
	}

	// --- Hardware quad derivatives for Toksvig specular AA (replaces 48 DPP shuffles!) ---
	vec3 dN1_dx = dFdxFine(N_world);
	vec3 dN1_dy = dFdyFine(N_world);
	float var_n1 = gmin(uintBitsToFloat(0x3f90c3bfu), dot(dN1_dx, dN1_dx) + dot(dN1_dy, dN1_dy));

	vec3 dN2_dx = dFdxFine(N_coat);
	vec3 dN2_dy = dFdyFine(N_coat);
	float var_n2 = gmin(uintBitsToFloat(0x3f90c3bfu), dot(dN2_dx, dN2_dx) + dot(dN2_dy, dN2_dy));

	// Normalize N_world (v48, v26, v44) & N_coat (v21, v2, v26) for cube + octahedral encoding.
	vec3 Nw = norm3(N_world);
	vec3 Nc = norm3(N_coat);

	// Cube-face UV of Nw (for MRT0.rg).
	float cube_u = fma(0.5, cubesc(Nw.x, Nw.y, Nw.z), 0.5);
	float cube_v = fma(0.5, cubetc(Nw.x, Nw.y, Nw.z), 0.5);
	uint cube_id_u = cvtu(cubeid(Nw.x, Nw.y, Nw.z));

	// Octahedral 12-bit encoding of Nw (for MRT4.rg low 24 bits).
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

	// Octahedral 16-bit encoding of Nc (for MRT5.rg).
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

	// --- Remaining PBR mask/roughness/AO/cavity texture lookups (image_3[17..20]) ---
	vec2 uv_det2 = vec2(srt_f(380u) * uv.x, srt_f(381u) * uv.y);
	vec2 s_img17 = texture(sampler2D(image_3[17], samplers[0]), uv, mip_bias).rg;
	vec2 s_img18 = texture(sampler2D(image_3[18], samplers[0]), uv, mip_bias).rg;
	vec2 s_img19 = texture(sampler2D(image_3[19], samplers[0]), uv, mip_bias).rg;
	vec3 s_img20 = texture(sampler2D(image_3[20], samplers[0]), uv_det2, mip_bias).rgb;

	bool arr_lt1 = (1.0 > arr_val);
	float coat_r_val = arr_lt1 ? s_img18.r : 0.0;
	float coat_g_val = arr_lt1 ? s_img18.g : 0.0;

	// Roughness, metallic, cavity, AO, and wetness blending (L2459-2605).
	float det_r_base = fma(srt_f(377u) - srt_f(376u), coat_n_blend, srt_f(376u));
	det_r_base = fma(srt_f(395u) - det_r_base, wet_eff, det_r_base);
	float r_coat = clamp01_nan0(s_img19.g * det_r_base);
	r_coat = clamp01_nan0(fma(srt_f(397u) - r_coat, streak_w, r_coat));
	r_coat = clamp01_nan0(fma(srt_f(379u) - r_coat, drop_w, r_coat));
	float r_dry = fma(wet_eff, srt_f(407u) - srt_f(396u), srt_f(396u));
	float r_blended = fma(gmin(1.0, s_img4), r_coat - r_dry, r_dry);
	float r_aa2 = 1.0 - r_blended;
	r_aa2 = r_aa2 * r_aa2;
	r_aa2 = clamp01_nan0(fma(uintBitsToFloat(0x3e22f981u), var_n2, r_aa2 * r_aa2));
	float coat_rough_final = clamp01_nan0(1.0 - inversesqrt(flushf(inversesqrt(flushf(r_aa2)))));
	uint coat_rough_u8 = cvtu(fma(255.0, coat_rough_final, 0.5));

	float s_408_mix = fma(uintBitsToFloat(0x3ed1eb85u), srt_f(408u) - srt_f(378u), srt_f(378u));
	float w_img8_s = srt_f(409u) * w_img8;
	float spec_base = fma(srt_f(382u) - s_408_mix, w_img8_s, s_408_mix);
	float spec_wet = fma(wet_pow, srt_f(411u) - srt_f(410u), srt_f(410u));
	float spec_comb = fma(gmin(1.0, s_img4), spec_base - spec_wet, spec_wet);

	float s_rough0 = fma(coat_n_blend, srt_f(412u) - srt_f(383u), srt_f(383u));
	s_rough0 = fma(srt_f(413u) - s_rough0, wet_eff, s_rough0);
	float rough_m = clamp01_nan0(spec_comb * s_rough0);
	rough_m = fma(srt_f(384u) - rough_m, streak_w, rough_m);
	float rough_dry = fma(wet_eff, srt_f(415u) - srt_f(414u), srt_f(414u));
	float rough_sub = fma(srt_f(385u) - rough_m, drop_w, rough_m - rough_dry);
	float rough_m_final = clamp01_nan0(fma(gmin(1.0, s_img4), rough_sub, rough_dry));
	uint rough_m_u8 = cvtu(fma(255.0, rough_m_final, 0.5));

	float ao_t0 = clamp01_nan0(srt_f(418u) * fma(srt_f(416u) - srt_f(417u), s_img19.r, srt_f(417u)));
	float ao_p0 = exp2(srt_f(391u) * log2(flushf(ao_t0)));
	float ao_t1 = fma(srt_f(420u) - srt_f(419u), s_img20.g, srt_f(419u)) * srt_f(421u);
	float ao_min = gmin(s_img8.g, ao_t1);
	float ao_clamped = clamp01_nan0(gmed3(1.0, ao_min, 0.0));
	uint ao_u8 = cvtu(fma(255.0, ao_clamped, 0.5));

	float w_img8_m1 = w_img8_s - 1.0;
	float sss_v = fma(fma(ao_p0, w_img8_m1, srt_f(386u)), coat_n_blend, ao_p0 * (-w_img8_m1));
	float wet_max = gmax(gmax(wet_eff, streak_w), drop_w);
	sss_v = fma(srt_f(392u) - sss_v, wet_max, sss_v);
	float sss_final = clamp01_nan0(fma(gmin(1.0, s_img4), sss_v - srt_f(387u), srt_f(387u)));
	uint sss_u8 = cvtu(fma(255.0, sss_final, 0.5));

	float cav_v = fma(srt_f(388u) - srt_f(424u), gmin(1.0, s_img4) * (fma(s_img3, s_img5.b - 1.0, 1.0) - 1.0), srt_f(388u));
	float cav_p = exp2(srt_f(390u) * log2(flushf(clamp01_nan0(cav_v))));
	float env_p = exp2(srt_f(393u) * log2(flushf(clamp01_nan0(srt_f(389u) * fma(srt_f(423u) - srt_f(422u), s_img20.b, srt_f(422u))))));
	float mul_p = exp2(srt_f(427u) * log2(flushf(clamp01_nan0(srt_f(425u) * srt_f(426u)))));
	float ao_all = gmin(gmin(env_p, cav_p), mul_p);
	ao_all = gmin(gmin(io1.rough_mod, ao_all), io2.rough_mod);
	ao_all = clamp01_nan0(gmin(gmin(io3.rough_mod, ao_all), io0.rough_mod));
	uint ao_all_u8 = cvtu(fma(255.0, ao_all, 0.5));
	uint mat_id_u = cvtu(srt_f(429u));
	uint mrt4_b = (mat_id_u << 8u) | ao_all_u8;

	// --- L2 Spherical Harmonics diffuse irradiance (buffers[4], 9 taps, L2597-2799) ---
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
	vec3 sh_s = sh_acc * srt_f(405u);
	vec3 sh_irr = vec3(gmax(0.0, sh_s.r), gmax(0.0, sh_s.g), gmax(0.0, sh_s.b)) * srt_f(404u);

	// --- Final MRT0..3 scalar terms & packing (L2640-2835) ---
	float s17_r = fma(s_img17.r - uintBitsToFloat(0x3d4ccccdu), gmin(1.0, s_img4), uintBitsToFloat(0x3d4ccccdu));
	float mrt2_r_val = clamp01_nan0(srt_f(402u) * fma(s17_r, srt_f(430u) - srt_f(428u), srt_f(428u)));
	mrt2_r_val = fma(srt_f(403u) - mrt2_r_val, coat_n_blend, mrt2_r_val);
	float mrt2_r = fma(uintBitsToFloat(0x3df8f8fau), clamp01_nan0((-w_img8_m1) * mrt2_r_val), uintBitsToFloat(0x3f20a0a1u));

	float mrt2_g = clamp01_nan0(fma(w_img8_m1, clamp01_nan0(srt_f(406u) * fma(srt_f(431u) - srt_f(432u), s_img17.g, srt_f(432u))), 1.0));

	float spec_b0 = clamp01_nan0(spec_base * fma(srt_f(433u) - srt_f(401u), wet_pow, srt_f(401u)));
	float mrt2_b = fma(gmin(1.0, s_img4), fma(coat_n_blend, coat_r_val - spec_b0, spec_b0 - spec_wet), spec_wet);

	// Main roughness + Toksvig AA for MRT0.b.
	float r_main0 = fma(srt_f(434u) - srt_f(394u), s_img20.r, srt_f(394u));
	r_main0 = fma(w_img8_s, srt_f(435u) - r_main0, r_main0);
	float r_main_w = clamp01_nan0(r_main0 * fma(srt_f(437u) - srt_f(398u), wet_pow, srt_f(398u)));
	float r_main_dry = fma(wet_pow, srt_f(438u) - srt_f(436u), srt_f(436u));
	float r_main = fma(gmin(1.0, s_img4), fma(coat_n_blend, coat_g_val - r_main_w, r_main_w - r_main_dry), r_main_dry);
	float rm_inv = 1.0 - r_main;
	rm_inv = rm_inv * rm_inv;
	float rm_aa = clamp01_nan0(fma(uintBitsToFloat(0x3e22f981u), var_n1, rm_inv * rm_inv));
	float rm_sqrt = inversesqrt(flushf(inversesqrt(flushf(rm_aa))));
	float rm_out = gmed3(1.0, -(rm_sqrt - 1.0), 0.0);
	float mrt0_b = 0.5 + (((cube_id_u & 1u) != 0u)
		? fma(uintBitsToFloat(0x3eff0000u), rm_out, uintBitsToFloat(0x3ac0300cu))
		: fma(uintBitsToFloat(0xbeff0000u), rm_out, uintBitsToFloat(0xbac0300cu)));
	float mrt0_a = uintBitsToFloat(0x3eaaaaabu) * float(cube_id_u >> 1u);

	// Specular occlusion for MRT1.a (L2754-2803).
	float ndv_clamped = clamp01_nan0(dot(Nw, view_dir));
	float ao_s = gmin(1.0, ao_min);
	float rm_sq = rm_sqrt * rm_sqrt;
	float spec_ao_exp = exp2(fma(-16.0, rm_sq, -1.0)) * log2(flushf(abs(ao_s + ndv_clamped)));
	float spec_ao_pow = fma(-fma(-7.0, rm_sq, 8.0), ndv_clamped, ndv_clamped + fma(-7.0, rm_sq, 8.0));
	float mrt1_a = clamp01_nan0(exp2(log2(flushf(clamp01_nan0(exp2(spec_ao_exp) + ao_s - 1.0))) * spec_ao_pow));

	// Final albedo RGB for MRT1.rgb (L2696-2828).
	float w_alb_b = clamp01_nan0(srt_f(439u) * gmin(1.0, arr_val));
	float t_lo = clamp01_nan0((1.0 / flushf(srt_f(441u) - srt_f(440u))) * (w_alb_b - srt_f(440u)));
	float sm_lo = t_lo * t_lo * fma(-2.0, t_lo, 3.0);
	float t_hi = clamp01_nan0((1.0 / flushf(srt_f(442u) - srt_f(441u))) * (w_alb_b - srt_f(441u)));
	float sm_hi = t_hi * t_hi * fma(-2.0, t_hi, 3.0);
	bool below_mid = (srt_f(441u) > w_alb_b);

	vec3 c_alt = vec3(srt_f(399u), srt_f(400u), srt_f(443u));
	vec3 alb_hi = vec3(
		(0.5 > alb_base.r) ? (c_alt.r * (2.0 * alb_base.r)) : fma(-(2.0 - 2.0 * alb_base.r), 1.0 - c_alt.r, 1.0),
		(0.5 > alb_base.g) ? (c_alt.g * (2.0 * alb_base.g)) : fma(-(2.0 - 2.0 * alb_base.g), 1.0 - c_alt.g, 1.0),
		(0.5 > alb_base.b) ? (c_alt.b * (2.0 * alb_base.b)) : fma(-(2.0 - 2.0 * alb_base.b), 1.0 - c_alt.b, 1.0)
	);
	vec3 alb_sel = below_mid ? mix(alb_t1, alb_t0, sm_lo) : mix(alb_t0, alb_hi, sm_hi);
	vec3 alb_mix = mix(alb_base, alb_sel, coat_n_blend);

	float dry_m = 1.0 - gmin(1.0, s_img4);
	vec3 alb_dry = mix(alb_pre_ov, alb_pre_ov * c_tint1, coat_n_blend);
	vec3 alb_wet_mix = mix(alb_mix, alb_dry, dry_m);
	float wet_dark = fma(drop_w, drop_w - streak_w, streak_w);
	vec3 alb_final = mix(alb_wet_mix, alb_wet_mix * srt_f(444u), wet_dark);

	// --- Exact 6-MRT G-buffer exports (L2830-2835) ---
	out_mrt_0 = unpack_rtz_rgba(cube_u, cube_v, mrt0_b, mrt0_a);
	out_mrt_1 = unpack_rtz_rgba(alb_final.r, alb_final.g, alb_final.b, mrt1_a);
	out_mrt_2 = unpack_rtz_rgba(mrt2_r, mrt2_g, mrt2_b, uintBitsToFloat(0x3f56d6d7u));
	out_mrt_3 = unpack_rtz_rgba(sh_irr.r, sh_irr.g, sh_irr.b, 0.0);

	uint mrt4_w0 = (ao_u8 << 24u) | oct_w_24;
	out_mrt_4 = uvec4(oct_w_24 & 0xffffu, mrt4_w0 >> 16u, mrt4_b & 0xffffu, 0u);

	uint mrt5_sr = ((sss_u8 << 8u) | rough_m_u8) & 0xffffu;
	out_mrt_5 = uvec4(oct_c_y & 0xffffu, oct_c_x & 0xffffu, coat_rough_u8 & 0xffffu, mrt5_sr);
}
