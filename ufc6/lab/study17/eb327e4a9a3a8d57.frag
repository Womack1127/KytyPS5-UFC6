#version 460
// Hand-written replacement for Pro full-screen post-FX pixel shader eb327e4a9a3a8d57
// (uber post-process: lens distortion, UV warp, spectral chromatic aberration / radial blur,
// bloom + lens dirt, auto-exposure, 32^3 ACEScct tetrahedral 3D LUT with material-mask bypass,
// dual-zone vignette, perceptual FP16-bit-space film grain, and optional IGN bit-space dithering).
// Replaces 4,330 SPIR-V instructions (760 bitcasts, 291 selects, 97 phis) from spv_eb327e4a9a3a8d57_r776.spvasm
// with clean native FP32 GLSL preserving the exact descriptor interface, float controls, NaN/signed-zero
// semantics, tetrahedral tie-breaking, RTZ export, and FMA order.
#extension GL_EXT_samplerless_texture_functions : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_spirv_intrinsics : require

layout(early_fragment_tests) in;

// Match translation float controls (spv_eb327e4a9a3a8d57_r776 line 16):
//   SignedZeroInfNanPreserve 32 (4461, cap 4466)
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4466], 4461, 32);

// GLSL.std.450 NMin (id 79) and NMax (id 80) for RDNA2 V_MIN/V_MAX NaN semantics.
spirv_instruction(set = "GLSL.std.450", id = 79) float nmin(float a, float b);
spirv_instruction(set = "GLSL.std.450", id = 80) float nmax(float a, float b);

// Exact descriptor interface of spv_eb327e4a9a3a8d57_r776.spvasm.
layout(push_constant) uniform BufferResource { uint w[32]; } vsharp;
layout(set = 1, binding = 57, std430) readonly buffer Buf { uint d[]; } buffers[2];
layout(set = 1, binding = 113, scalar) uniform UBuf { uint d[16384]; } uniform_buffers[1];
layout(set = 1, binding = 60) uniform texture2D image_3[7];
layout(set = 1, binding = 64) uniform texture3D image_7[1];
layout(set = 1, binding = 106) uniform sampler samplers[4];

layout(location = 1) in vec4 in_param_0;
layout(location = 0) out vec4 out_mrt_0;
layout(location = 1) out vec4 out_mrt_1;

// Flush fp32 denorms to signed zero (matches RDNA2 fp32 denorm-flush before rcp/sqrt).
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

// V_CVT_FLR_I32_F32 matching translator Floor + saturation/NaN handling.
uint cvt_flr_i32(float x) {
	bool n = isnan(x);
	bool lo = x <= -2.14748365e+09;
	bool hi = x >= 2.14748365e+09;
	float t = n ? 0.0 : (hi ? 2.14748352e+09 : (lo ? -2.14748365e+09 : floor(x)));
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

// Bounds-checked SSBO parameter load matching spv_eb327e4a9a3a8d57_r776.
uint buf0_u(uint base, uint idx) {
	uint a = base + idx;
	return (a < 536870848u) ? buffers[0].d[min(a, 536870848u)] : 0u;
}
float buf0_f(uint base, uint idx) {
	return uintBitsToFloat(buf0_u(base, idx));
}

// ACEScct forward transfer function (linear toe below 0.0078125, log2 above).
float acescct_encode(float v) {
	float vc = gmax(0.0, v);
	precise float lin_part = fma(10.5402374, vc, 0.072905533);
	precise float log_part = fma(0.0570776239, log2(vc), 0.55479455);
	float enc = (0.0078125 < v) ? log_part : lin_part;
	return clamp01_nan0(gmax(0.0, enc));
}

// ACEScct inverse transfer function (linear toe below 0.155251145, exp2 above).
float acescct_decode(float v) {
	precise float lin_part = fma(0.0948745236, v, -0.00691687781);
	precise float exp_arg  = fma(17.5200005, v, -9.72000027);
	float exp_part = exp2(exp_arg);
	return gmax(0.0, (0.155251145 < v) ? exp_part : lin_part);
}

void main() {
	const uint b0 = (vsharp.w[0] & 0xffu) >> 2u;
	const uint u0 = ((vsharp.w[0] >> 8u) & 0xffu) >> 2u;

	const uint flags = buf0_u(b0, 0u); // s34
	const float in_u = in_param_0.x;   // v15
	const float in_v = in_param_0.y;   // v16

	float uv_x = in_u; // v9
	float uv_y = in_v; // v10

	// Stage 1: Radial lens distortion (flags & 8).
	if ((flags & 8u) != 0u) {
		precise float du = -0.5 + in_u;
		precise float dv = -0.5 + in_v;
		precise float sx = buf0_f(b0, 16u) * du; // offset 64
		precise float sy = buf0_f(b0, 17u) * dv;
		precise float r2_0 = sx * sx;
		precise float r2 = fma(sy, sy, r2_0);

		float k1 = buf0_f(b0, 8u);  // offset 32 (s4)
		float k2 = buf0_f(b0, 9u);  // s5
		float ks = buf0_f(b0, 10u); // s6

		float k;
		if ((flags & 16u) != 0u) {
			precise float k_q = fma(k1, r2, 1.0);
			k = k_q;
		} else {
			float r = sqrt(flushf(r2));
			precise float k_a = fma(r, k2, k1);
			precise float k_b = fma(r2, k_a, 1.0);
			k = k_b;
		}
		precise float scale = ks * k;
		precise float nx = fma(du, scale, 0.5);
		precise float ny = fma(dv, scale, 0.5);
		uv_x = nx;
		uv_y = ny;
	}

	// Stage 2: 2D UV warp / refraction map + blur LOD (flags & 32).
	float lod = 0.0; // v20
	if ((flags & 32u) != 0u) {
		vec3 warp = textureLod(sampler2D(image_3[0], samplers[0]), vec2(uv_x, uv_y), 0.0).rgb;
		float lod_scale = buf0_f(b0, 11u); // offset 44 (s8)
		float wx_scale  = buf0_f(b0, 12u); // s9
		float wy_scale  = buf0_f(b0, 13u); // s10
		float wx_bias   = buf0_f(b0, 14u); // s11
		float wy_bias   = buf0_f(b0, 15u); // offset 60 (vcc_lo)

		precise float wz2 = warp.b * warp.b;
		precise float ux0 = wx_bias + uv_x;
		precise float uy0 = wy_bias + uv_y;
		precise float ux1 = fma(wx_scale, warp.r, ux0);
		precise float uy1 = fma(wy_scale, warp.g, uy0);
		precise float lod_arg = fma(wz2, lod_scale, 1.0);
		uv_x = ux1;
		uv_y = uy1;
		lod = log2(lod_arg);
	}

	// Stage 3: Scene color sample (single tap or spectral chromatic aberration / radial blur).
	float col_r, col_g, col_b, scene_a;
	if ((flags & 64u) != 0u) {
		precise float du = -0.5 + uv_x;
		precise float dv = -0.5 + uv_y;
		float ca_pow = buf0_f(b0, 66u); // offset 264 (s8)
		precise float step_x = buf0_f(b0, 64u) * du; // offset 256
		precise float step_y = buf0_f(b0, 65u) * dv;

		if (ca_pow > 0.0) {
			precise float rx = buf0_f(b0, 68u) * du; // offset 272
			precise float ry = buf0_f(b0, 69u) * dv;
			precise float r2_0 = rx * rx;
			precise float r2 = fma(ry, ry, r2_0);
			precise float p_arg = (ca_pow * log2(r2)) * 0.5; // V_MUL_F32.omod(3)
			float rad_scale = exp2(p_arg);
			precise float sx = rad_scale * step_x;
			precise float sy = rad_scale * step_y;
			step_x = sx;
			step_y = sy;
		}

		uint tap_count = buf0_u(b0, 67u); // offset 268 (s2)
		float half_taps = float(tap_count >> 1u);

		float base_u, base_v;
		if ((flags & 32768u) != 0u) {
			precise float ju = buf0_f(b0, 70u) * uv_x; // offset 280
			precise float jv = buf0_f(b0, 71u) * uv_y;
			float noise = texture(sampler2D(image_3[1], samplers[1]), vec2(ju, jv)).x;
			precise float j_off = -0.5 + noise;
			precise float bu0 = fma(step_x, j_off, uv_x);
			precise float bv0 = fma(step_y, j_off, uv_y);
			precise float bu1 = fma(-step_x, half_taps, bu0);
			precise float bv1 = fma(-step_y, half_taps, bv0);
			base_u = bu1;
			base_v = bv1;
		} else {
			precise float bu = fma(half_taps, -step_x, uv_x);
			precise float bv = fma(half_taps, -step_y, uv_y);
			base_u = bu;
			base_v = bv;
		}

		// Initial 3 unrolled taps (weights at buf0[72 + 4*i]).
		precise float u1 = step_x + base_u;
		precise float v1 = step_y + base_v;
		precise float u2 = fma(2.0, step_x, base_u);
		precise float v2 = fma(2.0, step_y, base_v);

		vec3 s0 = textureLod(sampler2D(image_3[2], samplers[0]), vec2(base_u, base_v), lod).rgb;
		vec3 s1 = textureLod(sampler2D(image_3[2], samplers[0]), vec2(u1, v1), lod).rgb;
		vec3 s2 = textureLod(sampler2D(image_3[2], samplers[0]), vec2(u2, v2), lod).rgb;

		precise float acc_r0 = buf0_f(b0, 72u) * s0.r;
		precise float acc_g0 = buf0_f(b0, 73u) * s0.g;
		precise float acc_b0 = buf0_f(b0, 74u) * s0.b;

		precise float acc_r1 = fma(buf0_f(b0, 76u), s1.r, acc_r0);
		precise float acc_g1 = fma(buf0_f(b0, 77u), s1.g, acc_g0);
		precise float acc_b1 = fma(buf0_f(b0, 78u), s1.b, acc_b0);

		precise float acc_r = fma(s2.r, buf0_f(b0, 80u), acc_r1);
		precise float acc_g = fma(s2.g, buf0_f(b0, 81u), acc_g1);
		precise float acc_b = fma(s2.b, buf0_f(b0, 82u), acc_b1);

		for (uint i = 3u; i < tap_count; i += 2u) {
			float fi0 = float(i);
			float fi1 = float(i + 1u);
			precise float tu0 = fma(step_x, fi0, base_u);
			precise float tv0 = fma(step_y, fi0, base_v);
			precise float tu1 = fma(step_x, fi1, base_u);
			precise float tv1 = fma(step_y, fi1, base_v);

			vec3 ta = textureLod(sampler2D(image_3[2], samplers[0]), vec2(tu0, tv0), lod).rgb;
			vec3 tb = textureLod(sampler2D(image_3[2], samplers[0]), vec2(tu1, tv1), lod).rgb;

			uint wb = 72u + i * 4u;
			precise float nr0 = fma(buf0_f(b0, wb + 0u), ta.r, acc_r);
			precise float ng0 = fma(buf0_f(b0, wb + 1u), ta.g, acc_g);
			precise float nb0 = fma(buf0_f(b0, wb + 2u), ta.b, acc_b);

			precise float nr1 = fma(buf0_f(b0, wb + 4u), tb.r, nr0);
			precise float ng1 = fma(buf0_f(b0, wb + 5u), tb.g, ng0);
			precise float nb1 = fma(buf0_f(b0, wb + 6u), tb.b, nb0);
			acc_r = nr1;
			acc_g = ng1;
			acc_b = nb1;
		}
		col_r = acc_r;
		col_g = acc_g;
		col_b = acc_b;
		scene_a = 1.0;
	} else {
		vec4 sc = textureLod(sampler2D(image_3[2], samplers[2]), vec2(uv_x, uv_y), lod);
		col_r = sc.r;
		col_g = sc.g;
		col_b = sc.b;
		scene_a = sc.a;
	}

	// Stage 4: Bloom + optional lens dirt (flags & 128, dirt flags & 2048).
	if ((flags & 128u) != 0u) {
		vec3 blm = textureLod(sampler2D(image_3[3], samplers[0]), vec2(uv_x, uv_y), 0.0).rgb;
		precise float br = buf0_f(b0, 20u) * blm.r; // offset 80
		precise float bg = buf0_f(b0, 21u) * blm.g;
		precise float bb = buf0_f(b0, 22u) * blm.b;

		if ((flags & 2048u) != 0u) {
			vec3 dirt = texture(sampler2D(image_3[4], samplers[0]), vec2(uv_x, uv_y)).rgb;
			float dr = clamp01_nan0(gmax(0.0, dirt.r));
			float dg = clamp01_nan0(gmax(0.0, dirt.g));
			float db = clamp01_nan0(gmax(0.0, dirt.b));
			// offset 560 = dwords 140..147 (gamma, scale), offset 592 = dwords 148..150 (bias)
			float er = exp2(buf0_f(b0, 140u) * log2(dr));
			float eg = exp2(buf0_f(b0, 141u) * log2(dg));
			float eb = exp2(buf0_f(b0, 142u) * log2(db));
			precise float mr = fma(er, buf0_f(b0, 144u), buf0_f(b0, 148u));
			precise float mg = fma(buf0_f(b0, 145u), eg, buf0_f(b0, 149u));
			precise float mb = fma(buf0_f(b0, 146u), eb, buf0_f(b0, 150u));
			precise float br2 = br * mr;
			precise float bg2 = bg * mg;
			precise float bb2 = bb * mb;
			br = br2;
			bg = bg2;
			bb = bb2;
		}
		col_r = br + col_r;
		col_g = bg + col_g;
		col_b = bb + col_b;
	}

	// Stage 5: Exposure scale (buf0[24..26]) + optional auto-exposure (uniform_buffers[0][u0], flags & 65536).
	precise float c_r = buf0_f(b0, 24u) * col_r; // offset 96
	precise float c_g = buf0_f(b0, 25u) * col_g;
	precise float c_b = buf0_f(b0, 26u) * col_b;
	if ((flags & 65536u) != 0u) {
		float auto_exp = uintBitsToFloat(uniform_buffers[0].d[u0]);
		precise float er = auto_exp * c_r;
		precise float eg = auto_exp * c_g;
		precise float eb = auto_exp * c_b;
		c_r = er;
		c_g = eg;
		c_b = eb;
	}

	// Stage 6: 32^3 ACEScct 3D LUT with tetrahedral interpolation (flags & 4, optional mask bypass flags & 1024).
	int mask_w = int(buf0_u(b0, 62u)); // offset 248
	int mask_h = int(buf0_u(b0, 63u));
	uint mx = cvti(in_u * float(mask_w));
	uint my = cvti(in_v * float(mask_h));
	uint mask_g = floatBitsToUint(texelFetch(image_3[5], ivec2(int(mx), int(my)), 0).g);
	bool bypass_lut = ((flags & 1024u) != 0u) && (bitfieldExtract(mask_g, 5, 3) == 2u);

	if (((flags & 4u) != 0u) && !bypass_lut) {
		// Linear Rec.709 -> ACEScg (AP1) 3x3 matrix.
		precise float b_ap0 = 0.0206160005 * c_r;
		precise float r_ap0 = 0.613097012  * c_r;
		precise float g_ap0 = 0.0701939985 * c_r;

		precise float b_ap1 = fma(c_g, 0.109569997, b_ap0);
		precise float r_ap1 = fma(c_g, 0.339522988, r_ap0);
		precise float g_ap1 = fma(c_g, 0.916354001, g_ap0);

		precise float b_ap = fma(c_b, 0.869814992, b_ap1);
		precise float r_ap = fma(c_b, 0.0473789982, r_ap1);
		precise float g_ap = fma(c_b, 0.013452, g_ap1);

		// ACEScct encode and scale to [0, 30.9999981] (0x41f7ffff).
		const float kMaxCoord = uintBitsToFloat(0x41f7ffffu);
		precise float bs0 = 31.0 * acescct_encode(b_ap);
		precise float rs0 = 31.0 * acescct_encode(r_ap);
		precise float gs0 = 31.0 * acescct_encode(g_ap);

		float bs = gmin(kMaxCoord, bs0);
		float rs = gmin(kMaxCoord, rs0);
		float gs = gmin(kMaxCoord, gs0);

		float fb = fract_f32(bs); // v12
		float fr = fract_f32(rs); // v13
		float fg = fract_f32(gs); // v17

		int ir = int(cvt_flr_i32(rs)); // v4
		int ig = int(cvt_flr_i32(gs)); // v5
		int ib = int(cvt_flr_i32(bs)); // v6

		// Exact 6-simplex tetrahedral classification (lines 363-415).
		bool s14 = (fb >= fr);
		bool s22 = !s14;
		bool s18 = (fr >= fg);
		bool s24 = !s18;
		bool vcc = (fg >= fb);
		bool s20 = !vcc;

		bool m_s16 = s18 && vcc;  // fr >= fg >= fb
		bool m_s20 = s20 && s22;  // fr >  fb >  fg
		bool m_s18 = s18 && s14;  // fb >= fr >= fg
		bool m_s14 = s24 && s20;  // fb >  fg >  fr
		bool m_s12 = vcc && s14;  // fg >= fb >= fr
		bool m_s22 = s24 && s22;  // fg >  fr >  fb

		// Ordered fractions (f_max, f_mid, f_min) in exact V_CNDMASK cascade order.
		float f_max = 0.0, f_mid = 0.0, f_min = 0.0;
		if (m_s16) { f_max = fr; f_mid = fg; f_min = fb; }
		if (m_s20) { f_max = fr; f_mid = fb; f_min = fg; }
		if (m_s18) { f_max = fb; f_mid = fr; f_min = fg; }
		if (m_s14) { f_max = fb; f_mid = fg; f_min = fr; }
		if (m_s12) { f_max = fg; f_mid = fb; f_min = fr; }
		if (m_s22) { f_max = fg; f_mid = fr; f_min = fb; }

		// Intermediate simplex vertices pA (+1 on max axis) and pB (+1 on max & mid axes).
		ivec3 pA = ivec3(
			ir + int(m_s20 || m_s16),
			ig + int(m_s22 || m_s12),
			ib + int(m_s14 || m_s18)
		);
		ivec3 pB = ivec3(
			ir + int(!(m_s12 || m_s14)),
			ig + int(!(m_s18 || m_s20)),
			ib + int(!(m_s22 || m_s16))
		);

		vec3 c000 = texelFetch(image_7[0], ivec3(ir, ig, ib), 0).rgb;
		vec3 c111 = texelFetch(image_7[0], ivec3(ir + 1, ig + 1, ib + 1), 0).rgb;
		vec3 cB   = texelFetch(image_7[0], pB, 0).rgb;
		vec3 cA   = texelFetch(image_7[0], pA, 0).rgb;

		precise float w000 = 1.0 - f_max;
		precise float wA   = f_max - f_mid;
		precise float wB   = f_mid - f_min;
		float w111 = f_min;

		precise float lr0 = c000.r * w000;
		precise float lg0 = c000.g * w000;
		precise float lb0 = c000.b * w000;

		precise float lr1 = fma(w111, c111.r, lr0);
		precise float lg1 = fma(c111.g, w111, lg0);
		precise float lb1 = fma(w111, c111.b, lb0);

		precise float lr2 = fma(wA, cA.r, lr1);
		precise float lg2 = fma(wA, cA.g, lg1);
		precise float lb2 = fma(cA.b, wA, lb1);

		precise float lr = fma(wB, cB.r, lr2);
		precise float lg = fma(cB.g, wB, lg2);
		precise float lb = fma(wB, cB.b, lb2);

		c_r = acescct_decode(lr);
		c_g = acescct_decode(lg);
		c_b = acescct_decode(lb);
	}

	// Stage 7: Dual-zone elliptical vignette (flags & 256).
	if ((flags & 256u) != 0u) {
		precise float vx = buf0_f(b0, 40u) * (buf0_f(b0, 60u) + in_u); // offset 160, 240
		precise float vy = buf0_f(b0, 41u) * (buf0_f(b0, 61u) + in_v);
		precise float r2_0 = vx * vx;
		precise float r2 = fma(vy, vy, r2_0);
		float radial = 1.0 - exp2(buf0_f(b0, 42u) * log2(clamp01_nan0(1.0 - r2)));

		float inv_w0 = 1.0 / flushf(buf0_f(b0, 50u)); // offset 200
		precise float z0_d = inv_w0 * (0.5 + (buf0_f(b0, 48u) - in_u)); // offset 192
		precise float z0_raw = fma(-z0_d, z0_d, 1.0);
		float z0 = clamp01_nan0(z0_raw);

		float inv_w1 = 1.0 / flushf(buf0_f(b0, 58u)); // offset 232
		precise float z1_d = inv_w1 * (0.5 + (buf0_f(b0, 56u) - in_u)); // offset 224
		precise float z1_raw = fma(-z1_d, z1_d, 1.0);
		float z1 = clamp01_nan0(z1_raw);

		precise float m0 = (buf0_f(b0, 47u) * radial) * z0; // offset 188 (s11)
		precise float m1 = (buf0_f(b0, 55u) * radial) * z1; // offset 220 (s15)

		precise float cr1 = fma(buf0_f(b0, 44u) - c_r, m0, c_r); // offset 176 (s8..s10)
		precise float cg1 = fma(buf0_f(b0, 45u) - c_g, m0, c_g);
		precise float cb1 = fma(buf0_f(b0, 46u) - c_b, m0, c_b);

		precise float cr2 = fma(buf0_f(b0, 52u) - cr1, m1, cr1); // offset 208 (s12..s14)
		precise float cg2 = fma(buf0_f(b0, 53u) - cg1, m1, cg1);
		precise float cb2 = fma(buf0_f(b0, 54u) - cb1, m1, cb1);
		c_r = cr2;
		c_g = cg2;
		c_b = cb2;
	}

	// Stage 8: Film grain in perceptual FP16-bit space (flags & 2).
	if ((flags & 2u) != 0u) {
		precise float gu = fma(buf0_f(b0, 32u), in_u, buf0_f(b0, 34u)); // offset 128
		precise float gv = fma(in_v, buf0_f(b0, 33u), buf0_f(b0, 35u));
		vec3 grain = texture(sampler2D(image_3[6], samplers[3]), vec2(gu, gv)).rgb;

		float gr = grain.r;
		float gg = grain.r;
		float gb = grain.r;
		if ((flags & 16384u) != 0u) {
			float sat = buf0_f(b0, 39u); // offset 156
			precise float l0 = 0.212599993 * grain.r;
			precise float l1 = fma(grain.g, 0.715200007, l0);
			precise float gl = fma(grain.b, 0.0722000003, l1);
			precise float sr = fma(sat, grain.r - gl, gl);
			precise float sg = fma(sat, grain.g - gl, gl);
			precise float sb = fma(sat, grain.b - gl, gl);
			gr = sr;
			gg = sg;
			gb = sb;
		}

		float str_r = buf0_f(b0, 36u); // offset 144
		float str_g = buf0_f(b0, 37u);
		float str_b = buf0_f(b0, 38u);

		if ((flags & 4096u) != 0u) {
			precise float cl0 = 0.212599993 * c_r;
			precise float cl1 = fma(c_g, 0.715200007, cl0);
			precise float cl  = fma(c_b, 0.0722000003, cl1);

			float min_l = buf0_f(b0, 136u); // offset 544 (s8..s11)
			float max_l = buf0_f(b0, 137u);
			float lo_s  = buf0_f(b0, 138u);
			float hi_s  = buf0_f(b0, 139u);
			float inv_span = 1.0 / flushf(0.00100000005 + (max_l - min_l));

			precise float lp_f = fma(buf0_f(b0, 28u), cl, -0.0); // offset 112
			uint lp_u16 = packHalf2x16(vec2(lp_f, 0.0)) & 0xffffu;
			precise float lp_n = fma(buf0_f(b0, 29u), float(lp_u16), -min_l);
			precise float t_raw = inv_span * lp_n;
			precise float scale = fma(clamp01_nan0(t_raw), hi_s - lo_s, lo_s);

			str_r = str_r * scale;
			str_g = str_g * scale;
			str_b = str_b * scale;
		}

		float p_pre   = buf0_f(b0, 28u); // offset 112 (s4)
		float p_norm  = buf0_f(b0, 29u); // s5
		float p_post  = buf0_f(b0, 30u); // s6
		float p_scale = buf0_f(b0, 31u); // s7

		precise float r_enc = fma(p_pre, c_r, -0.0);
		precise float g_enc = fma(p_pre, c_g, -0.0);
		precise float b_enc = fma(p_pre, c_b, -0.0);

		uint r_h = packHalf2x16(vec2(r_enc, 0.0)) & 0xffffu;
		uint g_h = packHalf2x16(vec2(g_enc, 0.0)) & 0xffffu;
		uint b_h = packHalf2x16(vec2(b_enc, 0.0)) & 0xffffu;

		precise float r_g0 = fma(-0.5 + gr, str_r, p_norm * float(r_h));
		precise float g_g0 = fma(-0.5 + gg, str_g, p_norm * float(g_h));
		precise float b_g0 = fma(-0.5 + gb, str_b, p_norm * float(b_h));

		uint r_out_h = cvtu(p_scale * clamp01_nan0(r_g0)) & 0xffffu;
		uint g_out_h = cvtu(p_scale * clamp01_nan0(g_g0)) & 0xffffu;
		uint b_out_h = cvtu(p_scale * clamp01_nan0(b_g0)) & 0xffffu;

		precise float rf = fma(p_post, unpackHalf2x16(r_out_h).x, -0.0);
		precise float gf = fma(p_post, unpackHalf2x16(g_out_h).x, -0.0);
		precise float bf = fma(p_post, unpackHalf2x16(b_out_h).x, -0.0);
		c_r = rf;
		c_g = gf;
		c_b = bf;
	}

	// Stage 9: Alpha selection (verified against spv lines 3904-3990 & 4215-4217:
	// when (flags & 0x2000) != 0, V_CNDMASK selects scene_a; otherwise 1.0).
	float out_a = ((flags & 8192u) != 0u) ? scene_a : 1.0;

	// Stage 10: Optional IGN bit-space dithering (buf0[152] = offset 608 != 0).
	if (buf0_u(b0, 152u) != 0u) {
		precise float px = buf0_f(b0, 2u) * in_u; // offset 8
		precise float py = buf0_f(b0, 3u) * in_v;
		float seed = buf0_f(b0, 153u); // offset 612

		precise float ign_x = fma(0.0671105608, px, seed);
		precise float ign_base = fma(py, 0.00583714992, ign_x);

		precise float ng_in = 52.9829178 * fract_f32(ign_base);
		precise float nr_in = 52.9829178 * fract_f32(0.251941085 + ign_base);
		precise float nb_in = 52.9829178 * fract_f32(0.168853834 + ign_base);

		precise float ng = fma(131072.0, fract_f32(ng_in), -65536.0);
		precise float nr = fma(131072.0, fract_f32(nr_in), -65536.0);
		precise float nb = fma(262144.0, fract_f32(nb_in), -131072.0);

		uint ug = cvti(ng) + floatBitsToUint(c_g);
		uint ur = floatBitsToUint(c_r) + cvti(nr);
		uint ub = cvti(nb) + floatBitsToUint(c_b);

		int ig = int(ug), ir = int(ur), ib = int(ub);
		c_g = uintBitsToFloat(uint(max(-ig, ig)));
		c_r = uintBitsToFloat(uint(max(-ir, ir)));
		c_b = uintBitsToFloat(uint(max(-ib, ib)));
	}

	// RTZ FP16 export to both MRT0 and MRT1.
	uint rg_pk = f32_to_f16_rtz_u16(c_r) | (f32_to_f16_rtz_u16(c_g) << 16u);
	uint ba_pk = f32_to_f16_rtz_u16(c_b) | (f32_to_f16_rtz_u16(out_a) << 16u);
	vec2 rg_out = unpackHalf2x16(rg_pk);
	vec2 ba_out = unpackHalf2x16(ba_pk);
	vec4 out_rgba = vec4(rg_out.x, rg_out.y, ba_out.x, ba_out.y);
	out_mrt_0 = out_rgba;
	out_mrt_1 = out_rgba;
}
