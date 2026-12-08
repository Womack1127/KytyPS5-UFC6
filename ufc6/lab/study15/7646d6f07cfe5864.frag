#version 460
// Hand-written replacement for UFC 6 PS5 pixel shader 7646d6f07cfe5864
// (Forward-lit Frostbite hair/fur/transparent-cutout shader: dithered alpha + depth-peel,
//  cascaded sun PCF shadow, clustered LTC area + punctual lights with IES/PCF/cookie,
//  L2 SH indirect diffuse, clustered sphere/box reflection probes, cloud shadow, fog, RTZ fp16 export).
//
// Interface matches spv_7646d6f07cfe5864_r1088.spvasm (xxh3 9dfc496105e01426) exactly:
// - OriginUpperLeft, SignedZeroInfNanPreserve 32
// - in_param_0..6 (smooth vec4), in_param_7 (flat vec4), out_mrt_0 (vec4)
// - push_constant vsharp (uint w[32])
// - set 1: binding 57 buffers[6] (NonWritable), binding 60 image_3[9], binding 61 image_4[6],
//          binding 81 image_24[4], binding 106 samplers[8], binding 108 bda_pagetable,
//          binding 109 fault_buffer, binding 110 flattened_srt.

#extension GL_KHR_shader_subgroup_basic : require
#extension GL_KHR_shader_subgroup_ballot : require
#extension GL_KHR_shader_subgroup_shuffle : require
#extension GL_KHR_shader_subgroup_vote : require
#extension GL_KHR_shader_subgroup_arithmetic : require
#extension GL_ARB_gpu_shader_int64 : require
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_spirv_intrinsics : require

layout(origin_upper_left) in vec4 gl_FragCoord;

// Match translation float mode: SignedZeroInfNanPreserve 32 (mode 4461, cap 4466).
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4466], 4461, 32);

// GLSL.std.450 NMin (id 79) and NMax (id 80) for RDNA2 V_MIN_F32 / V_MAX_F32 NaN semantics.
spirv_instruction(set = "GLSL.std.450", id = 79) float nmin(float a, float b);
spirv_instruction(set = "GLSL.std.450", id = 80) float nmax(float a, float b);

// Core SPIR-V shadow sampling ops so a single uniform sampler samplers[8] array can be paired
// with both regular textures (image_3/image_4) and depth-compare textures (image_24).
spirv_instruction(id = 89) float sampleDref(sampler2D s, vec2 coord, float dref);
spirv_instruction(id = 97) vec4 gatherDref(sampler2D s, vec2 coord, float dref);

layout(location = 0) in vec4 in_param_0;
layout(location = 1) in vec4 in_param_1;
layout(location = 2) in vec4 in_param_2;
layout(location = 3) in vec4 in_param_3;
layout(location = 4) in vec4 in_param_4;
layout(location = 5) in vec4 in_param_5;
layout(location = 6) in vec4 in_param_6;
layout(location = 7) flat in vec4 in_param_7;

layout(location = 0) out vec4 out_mrt_0;

layout(push_constant) uniform BufferResource { uint w[32]; } vsharp;
layout(set = 1, binding = 57, std430) readonly buffer Buf { uint d[]; } buffers[6];
layout(set = 1, binding = 60) uniform texture2D image_3[9];
layout(set = 1, binding = 61) uniform texture2DArray image_4[6];
layout(set = 1, binding = 81) uniform texture2D image_24[4];
layout(set = 1, binding = 106) uniform sampler samplers[8];
layout(set = 1, binding = 108, std430) readonly buffer BdaPageTable { uint64_t d[]; } bda_pagetable;
layout(set = 1, binding = 109, std430) buffer FaultBuffer { uint d[]; } fault_buffer;
layout(set = 1, binding = 110, std430) readonly buffer FlattenedSrt { uint d[]; } flattened_srt;

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer BdaU32 { uint v; };
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer BdaF32x8 { float v[8]; };
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer BdaF32x12 { float v[12]; };

const uint CAP  = 536870848u;
const uint BCAP = 2147483392u;

#define SRTU(i) (flattened_srt.d[(i)])
#define SRTF(i) uintBitsToFloat(flattened_srt.d[(i)])
#define LD(b, i) ((i) < CAP ? buffers[b].d[min((i), CAP)] : 0u)
#define LDF(b, i) uintBitsToFloat(LD(b, i))
#define BIDX(a, base) (min(((a) >= (base)) ? (a) : BCAP, BCAP) >> 2u)

// ---- RDNA2 / translator exact math helpers ----

float flushf(float x) {
	uint u = floatBitsToUint(x);
	return uintBitsToFloat((u & 0x7f800000u) == 0u ? (u & 0x80000000u) : u);
}

float rcp(float x)  { return 1.0 / flushf(x); }
float rsq(float x)  { return inversesqrt(flushf(x)); }
float fsqrt(float x){ return sqrt(flushf(x)); }
float flog2(float x){ return log2(flushf(x)); }
float fexp2(float x){ return exp2(flushf(x)); }
float fcos_turns(float x) { return cos(fract(x) * uintBitsToFloat(0x40c90fdbu)); }

float gmax(float a, float b) {
	uint ua = floatBitsToUint(a), ub = floatBitsToUint(b);
	return ((ua | ub) & 0x7fffffffu) == 0u ? uintBitsToFloat(ua & ub) : nmax(a, b);
}

float gmin(float a, float b) {
	uint ua = floatBitsToUint(a), ub = floatBitsToUint(b);
	return ((ua | ub) & 0x7fffffffu) == 0u ? uintBitsToFloat(ua | ub) : nmin(a, b);
}

float gmax3(float a, float b, float c) { return gmax(gmax(a, b), c); }
float gmin3(float a, float b, float c) { return gmin(gmin(a, b), c); }

float sat(float x) { return isnan(x) ? 0.0 : clamp(x, 0.0, 1.0); }

float gfract(float x) {
	float f = fract(x);
	return f > 0.99999994 ? 0.99999994 : f;
}

uint cvtu(float x) {
	bool big = x >= 4.2949673e+09;
	float t = (isnan(x) || x <= 0.0) ? 0.0 : trunc(x);
	return big ? 0xffffffffu : uint(big ? 4.29496704e+09 : t);
}

int cvti_flr(float x) {
	float fx = floor(x);
	bool n = isnan(fx);
	bool lo = fx <= -2.14748365e+09;
	bool hi = fx >=  2.14748365e+09;
	float t = n ? 0.0 : (hi ? 2.14748352e+09 : (lo ? -2.14748365e+09 : trunc(fx)));
	int r = int(t);
	return n ? 0 : (lo ? -2147483648 : (hi ? 2147483647 : r));
}

int cvti(float x) {
	bool n = isnan(x);
	bool lo = x <= -2.14748365e+09;
	bool hi = x >=  2.14748365e+09;
	float t = n ? 0.0 : (hi ? 2.14748352e+09 : (lo ? -2.14748365e+09 : trunc(x)));
	int r = int(t);
	return n ? 0 : (lo ? -2147483648 : (hi ? 2147483647 : r));
}

int imed3(int a, int b, int c) {
	return max(min(a, b), min(max(a, b), c));
}

// Software fp32->fp16 round-toward-zero matching V_CVT_PKRTZ_F16_F32 in spv_7646d6f07cfe5864_r1088.
uint f32_to_f16_rtz(float x) {
	uint u = floatBitsToUint(x);
	uint s = (u >> 16u) & 0x8000u;
	uint e = (u >> 23u) & 0xffu;
	uint m = u & 0x7fffffu;
	if (e == 255u) return s | (m == 0u ? 0x7c00u : (0x7e00u | (m >> 13u)));
	if (e >= 143u) return s | 0x7bffu;
	if (e <  103u) return s;
	if (e <= 112u) return s | ((m | 0x800000u) >> (126u - e));
	return s | ((e - 112u) << 10u) | (m >> 13u);
}

// ---- Guest BDA page-table lookup (exact match to %get_bda_pointer + fault_buffer OpAtomicOr) ----

uint64_t get_bda_pointer(uint64_t addr) {
	bool hi = addr >= 8796093022208ul;
	uint64_t adj = hi ? (addr - 7696581394432ul) : addr;
	uint64_t page64 = adj >> 14ul;
	uint page = uint(page64);
	bool valid = (hi || addr < 1099511627776ul) && (page64 < 100663296ul);
	uint64_t base = bda_pagetable.d[valid ? page : 0u];
	if (valid && base == 0ul) {
		atomicOr(fault_buffer.d[page >> 5u], 1u << (page & 31u));
	}
	return (valid && base != 0ul) ? (base + (addr & 16383ul)) : 0ul;
}

uint bda_load_u32(uint64_t addr) {
	uint64_t p = get_bda_pointer(addr);
	return p != 0ul ? BdaU32(p).v : 0u;
}

float bda_load_f32(uint64_t addr) {
	return uintBitsToFloat(bda_load_u32(addr));
}

// Fast batched 8-float BDA load: 1 page-table lookup when inside a single 16KB page.
void bda_load_f32x8(uint64_t addr, out float o[8]) {
	if (((addr & 16383ul) + 32ul) <= 16384ul) {
		uint64_t p = get_bda_pointer(addr);
		if (p != 0ul) {
			BdaF32x8 b = BdaF32x8(p);
			o[0] = b.v[0]; o[1] = b.v[1]; o[2] = b.v[2]; o[3] = b.v[3];
			o[4] = b.v[4]; o[5] = b.v[5]; o[6] = b.v[6]; o[7] = b.v[7];
		} else {
			o[0] = 0.0; o[1] = 0.0; o[2] = 0.0; o[3] = 0.0;
			o[4] = 0.0; o[5] = 0.0; o[6] = 0.0; o[7] = 0.0;
		}
	} else {
		for (uint i = 0u; i < 8u; ++i) o[i] = bda_load_f32(addr + uint64_t(i << 2u));
	}
}

void bda_load_f32x12(uint64_t addr, out float o[12]) {
	if (((addr & 16383ul) + 48ul) <= 16384ul) {
		uint64_t p = get_bda_pointer(addr);
		if (p != 0ul) {
			BdaF32x12 b = BdaF32x12(p);
			for (uint i = 0u; i < 12u; ++i) o[i] = b.v[i];
		} else {
			for (uint i = 0u; i < 12u; ++i) o[i] = 0.0;
		}
	} else {
		for (uint i = 0u; i < 12u; ++i) o[i] = bda_load_f32(addr + uint64_t(i << 2u));
	}
}

// ---- Shared PCF shadow kernel filter (exact match to all 4 PCF sites) ----

float eval_pcf(uint img_idx, uint64_t s0_base,
               float su, float sv, float dref, float texel_size, float inv_texel_size,
               uint k_size, uint k_offset, uint k_stride) {
	float px = fma(inv_texel_size, su, -0.5);
	float py = fma(inv_texel_size, sv, -0.5);
	uint half_k = (k_size - 1u) >> 1u;
	float step2 = 2.0 * texel_size;
	int ix = cvti_flr(px) - int(half_k);
	int iy = cvti_flr(py) - int(half_k);
	float fx = gfract(px);
	float fy = gfract(py);
	float omx = 1.0 - fx;
	float omy = 1.0 - fy;
	float w11 = fx * fy;
	float w01 = fy * omx;
	float w10 = fx * omy;
	float w00 = omx * omy;
	float u0 = fma(texel_size, float(ix), texel_size);
	float v_cur = fma(texel_size, float(iy), texel_size);
	uint row_stride = k_stride << 1u;
	uint row_off = k_offset;
	precise float acc = 0.0;

	for (uint y = 0u; y < k_size; y += 2u) {
		float u_cur = u0;
		for (uint x = 0u; x < k_size; x += 2u) {
			vec4 g;
			if (img_idx == 1u) {
				g = gatherDref(sampler2D(image_24[1], samplers[3]), vec2(u_cur, v_cur), dref);
			} else if (img_idx == 2u) {
				g = gatherDref(sampler2D(image_24[2], samplers[2]), vec2(u_cur, v_cur), dref);
			} else {
				g = gatherDref(sampler2D(image_24[3], samplers[3]), vec2(u_cur, v_cur), dref);
			}
			uint idx0 = row_off + x;
			uint idx1 = idx0 + k_stride;
			float k0[8], k1[8];
			bda_load_f32x8(s0_base + 1376ul + uint64_t((idx0 << 4u) & ~3u), k0);
			bda_load_f32x8(s0_base + 1376ul + uint64_t((idx1 << 4u) & ~3u), k1);
			// Weighted bilinear tap weights matching RDNA2 order (w11, w01, w10, w00)
			float c0 = fma(k0[3], w00, fma(k0[2], w10, fma(k0[1], w01, k0[0] * w11)));
			float c1 = fma(k0[7], w00, fma(k0[6], w10, fma(k0[5], w01, k0[4] * w11)));
			float c2 = fma(k1[3], w00, fma(k1[2], w10, fma(k1[1], w01, k1[0] * w11)));
			float c3 = fma(k1[7], w00, fma(k1[6], w10, fma(k1[5], w01, k1[4] * w11)));
			acc = fma(c0, g.w, acc);
			acc = fma(c1, g.z, acc);
			acc = fma(c2, g.x, acc);
			acc = fma(c3, g.y, acc);
			u_cur += step2;
		}
		v_cur += step2;
		row_off += row_stride;
	}
	return acc;
}

// ---- Shared LTC polygon edge integrator (Heitz 2016) ----

vec3 ltc_edge(vec3 a, vec3 b) {
	float c = fma(b.z, a.z, fma(a.y, b.y, a.x * b.x));
	float ac = abs(c);
	float num = fma(c * c, uintBitsToFloat(0x3c6de7d0u), uintBitsToFloat(0x3efe3748u) * ac) + uintBitsToFloat(0x3f5ab9dcu);
	float den = fma(ac, uintBitsToFloat(0x40852c6cu) + ac, uintBitsToFloat(0x405ab9dcu));
	float y = rcp(den) * num;
	if (!(c > 0.0)) {
		y = fma(0.5, rsq(gmax(uintBitsToFloat(0x33d6bf95u), fma(-c, c, 1.0))), -y);
	}
	vec3 cr = vec3(
		fma(b.y, -a.z, a.y * b.z),
		fma(b.z, -a.x, a.z * b.x),
		fma(b.x, -a.y, a.x * b.y)
	);
	return y * cr;
}

float ltc_quad_eval(vec3 t0, vec3 t1, vec3 t2, vec3 t3, vec4 m) {
	vec3 L0 = vec3(fma(t0.z, m.z, m.x * t0.x), t0.y, fma(t0.z, m.w, m.y * t0.x));
	vec3 L1 = vec3(fma(t1.z, m.z, m.x * t1.x), t1.y, fma(t1.z, m.w, m.y * t1.x));
	vec3 L3 = vec3(fma(t3.z, m.z, m.x * t3.x), t3.y, fma(t3.z, m.w, m.y * t3.x));

	vec3 d1 = L1 - L0;
	vec3 d3 = L3 - L0;
	float cx = fma(d3.y, -d1.z, d1.y * d3.z);
	float cy = fma(d3.z, -d1.x, d1.z * d3.x);
	float cz = fma(d3.x, -d1.y, d1.x * d3.y);
	float lhs = fma(cy, L0.y, L0.x * cx);
	float rhs = (-L0.z) * cz;
	if (lhs < rhs) return 0.0;

	vec3 L2 = vec3(fma(t2.z, m.z, m.x * t2.x), t2.y, fma(t2.z, m.w, m.y * t2.x));
	L0 *= rsq(fma(L0.z, L0.z, fma(L0.y, L0.y, L0.x * L0.x)));
	L1 *= rsq(fma(L1.z, L1.z, fma(L1.y, L1.y, L1.x * L1.x)));
	L2 *= rsq(fma(L2.z, L2.z, fma(L2.y, L2.y, L2.x * L2.x)));
	L3 *= rsq(fma(L3.z, L3.z, fma(L3.y, L3.y, L3.x * L3.x)));

	vec3 F = ltc_edge(L0, L1) + ltc_edge(L1, L2) + ltc_edge(L2, L3) + ltc_edge(L3, L0);
	float len2 = fma(F.z, F.z, fma(F.y, F.y, F.x * F.x));
	float len = fsqrt(len2);
	return gmax(0.0, rcp(1.0 + len) * (F.z + len2));
}

// Polynomial atan2 matching RDNA2 IES / cubic solver atan2.
float poly_atan2_pos(float y, float x) {
	float ax = abs(x), ay = abs(y);
	float mx = gmax(ax, ay), mn = gmin(ax, ay);
	float a = rcp(mx) * mn;
	float s = a * a;
	float r = fma(uintBitsToFloat(0x3caaae29u), s, uintBitsToFloat(0xbdae5a36u));
	r = fma(r, s, uintBitsToFloat(0x3e3876e2u));
	r = fma(r, s, uintBitsToFloat(0xbea91cf3u));
	r = fma(r, s, uintBitsToFloat(0x3f7ff738u));
	float t = fma(-2.0, a * r, uintBitsToFloat(0x3fc90fdbu));
	float base = (ax < ay) ? t : 0.0;
	base += (x < 0.0) ? uintBitsToFloat(0xc0490fdbu) : 0.0;
	float res = fma(r, a, base);
	return (gmin(-x, y) < 0.0) ? -res : res;
}

// ---- Shared LTC Disk/Ellipsoid integrator (Heitz & Hill 2017, Area Subtype 4) ----

float ltc_disk_eval(vec3 C_in, vec3 V1_in, vec3 V2_in, vec4 m) {
	vec3 C  = vec3(fma(C_in.z,  m.z, m.x * C_in.x),  C_in.y,  fma(C_in.z,  m.w, m.y * C_in.x));
	vec3 V1 = vec3(fma(V1_in.z, m.z, m.x * V1_in.x), V1_in.y, fma(V1_in.z, m.w, m.y * V1_in.x));
	vec3 V2 = vec3(fma(V2_in.z, m.z, m.x * V2_in.x), V2_in.y, fma(V2_in.z, m.w, m.y * V2_in.x));

	float cx = fma(V1.y, -V2.z, V2.y * V1.z);
	float cy = fma(V1.z, -V2.x, V2.z * V1.x);
	float cz = fma(V1.x, -V2.y, V2.x * V1.y);
	float det = fma(cz, C.z, fma(cy, C.y, C.x * cx));
	if (det < uintBitsToFloat(0x3727c5acu)) return 0.0;

	float d11 = fma(V1.z, V1.z, fma(V1.y, V1.y, V1.x * V1.x));
	float d22 = fma(V2.z, V2.z, fma(V2.y, V2.y, V2.x * V2.x));
	float d12 = fma(V2.z, V1.z, fma(V2.y, V1.y, V2.x * V1.x));

	float a, b;
	vec3 u1, u2;
	float prod = d22 * d11;
	if (abs(d12) * rsq(prod) > uintBitsToFloat(0x3a51b717u)) {
		float tr = d22 + d11;
		float sd = fsqrt(fma(-d12, d12, prod));
		float sq_m = fsqrt(fma(-2.0, sd, tr)) * 0.5;
		float sq_p = fsqrt(fma( 2.0, sd, tr));
		float l1 = fma( 0.5, sq_p, sq_m);
		float l2 = fma(-0.5, sq_p, sq_m);
		float s1 = l1 * l1;
		float s2 = l2 * l2;
		vec3 e1, e2;
		if (d22 > d11) {
			e1 = fma(vec3(s2 - d22), V1, V2 * d12);
			e2 = fma(vec3(s1 - d22), V1, V2 * d12);
		} else {
			e1 = fma(vec3(s2 - d11), V2, V1 * d12);
			e2 = fma(vec3(s1 - d11), V2, V1 * d12);
		}
		a = rcp(s2);
		b = rcp(s1);
		u1 = e1 * rsq(fma(e1.z, e1.z, fma(e1.y, e1.y, e1.x * e1.x)));
		u2 = e2 * rsq(fma(e2.z, e2.z, fma(e2.y, e2.y, e2.x * e2.x)));
	} else {
		u1 = V1 * rsq(d11);
		u2 = V2 * rsq(d22);
		a = rcp(d11);
		b = rcp(d22);
	}

	vec3 u3 = vec3(
		fma(-u2.z, u1.y, u1.z * u2.y),
		fma(-u2.x, u1.z, u1.x * u2.z),
		fma(-u2.y, u1.x, u1.y * u2.x)
	);
	if (fma(u3.y, C.y, u3.x * C.x) < (-C.z) * u3.z) u3 = -u3;

	float c1 = fma(C.z, u1.z, fma(C.y, u1.y, u1.x * C.x));
	float c2 = fma(C.z, u2.z, fma(C.y, u2.y, u2.x * C.x));
	float c3 = fma(C.z, u3.z, fma(C.y, u3.y, u3.x * C.x));
	float inv_c3 = rcp(c3);
	float c3_sq = c3 * c3;
	float t1 = inv_c3 * c1;
	float t2 = inv_c3 * c2;
	float aa = b * c3_sq;
	float bb = a * c3_sq;

	float t1_sq = t1 * t1;
	float t2_sq_1 = fma(t2, t2, 1.0);
	float s_ab = fma(-a, c3_sq, -aa);
	float ab = aa * bb;
	float q1 = fma(-bb, t1_sq, fma(-aa, t2_sq_1, -bb));
	float q2 = fma(ab, fma(t1, t1, t2_sq_1), s_ab);

	float p1 = fma(uintBitsToFloat(0x3eaaaaabu), q1, uintBitsToFloat(0x3eaaaaabu));
	float p2 = uintBitsToFloat(0x3eaaaaabu) * q2;
	float p1_2 = fma(uintBitsToFloat(0x3f2aaaabu), q1, uintBitsToFloat(0x3f2aaaabu));
	float d_a = fma(-p1, p1, p2);
	float d_b = fma(-p2, p1, ab);
	float d_c = fma(-p2, p2, ab * p1);

	float disc = gmax(0.0, fma(-d_b, d_b, (d_a * d_c) * 4.0));
	float sdisc = fsqrt(disc);
	float r_num = fma((1.0 + q1) * d_a, uintBitsToFloat(0xbf2aaaabu), d_b);
	float phi1 = poly_atan2_pos(sdisc, -r_num);
	float a1 = uintBitsToFloat(0x3d594cafu) * phi1;
	float a2 = fma(uintBitsToFloat(0x3eaaaaabu), phi1, uintBitsToFloat(0x40060a92u)) * uintBitsToFloat(0x3e22f983u);
	float sr_a = fsqrt(-d_a) * 2.0;
	float c_a1 = fcos_turns(a1);
	float c_a2 = fcos_turns(a2);
	float r1 = fma((fma(sr_a, c_a2, c_a1 * sr_a) > p1_2) ? c_a1 : c_a2, sr_a, -p1);

	float r2_num = fma(-d_c, uintBitsToFloat(0x3f2aaaabu) * q2, ab * d_b);
	float phi2 = poly_atan2_pos(sdisc * ab, r2_num);
	float b1 = uintBitsToFloat(0x3d594cafu) * phi2;
	float b2 = fma(uintBitsToFloat(0x3eaaaaabu), phi2, uintBitsToFloat(0x40060a92u)) * uintBitsToFloat(0x3e22f983u);
	float sr_c = fsqrt(-d_c) * 2.0;
	float c_b1 = fcos_turns(b1);
	float c_b2 = fcos_turns(b2);
	float r2_raw = fma((fma(sr_c, c_b2, c_b1 * sr_c) < (uintBitsToFloat(0x3f2aaaabu) * q2)) ? c_b1 : c_b2, sr_c, 0.0);
	float r2_den = fma(q2, uintBitsToFloat(0x3eaaaaabu), r2_raw);

	float r2 = (-ab) * rcp(r2_den);
	float r3_t = fma(-r1, r2_den, ab);
	float r3 = rcp(fma(r2_den, p2, (-p1) * r3_t)) * fma(r1, ab * p1, p2 * r3_t);

	// Sort (r1, r2, r3) into (lam1 <= lam2 <= lam3) matching exact RDNA2 compare network
	float m_23 = gmin(r2, r3);
	float m_31 = gmin(r3, r1);
	float t_a  = (r1 < m_23) ? r1 : r3;
	float t_b  = (r1 < m_23) ? r3 : r1;
	float lam3 = (r2 < m_31) ? r1 : t_b;
	float lam2 = (r2 < m_31) ? r3 : r2;
	float lam1 = (r2 < m_31) ? r2 : t_a;

	float k1 = (rcp(fma(a, c3_sq, -lam1)) * t1) * bb;
	float k2 = (rcp(fma(b, c3_sq, -lam1)) * t2) * aa;
	vec3 dir = fma(vec3(k2), u2, fma(vec3(k1), u1, u3));
	float nz = dir.z * rsq(fma(dir.z, dir.z, fma(dir.y, dir.y, dir.x * dir.x)));
	float lut_u = fma(uintBitsToFloat(0x3efe0000u), nz, 0.5);

	float inv_l3 = rcp(lam3);
	float inv_l2 = rcp(lam2);
	float ratio3 = (-lam1) * inv_l3;
	float ratio2 = (-lam1) * inv_l2;
	float ff = fsqrt(ratio3 * ratio2) * rsq(fma(fma(-lam1, inv_l2, 1.0), ratio3, fma(-lam1, inv_l2, 1.0)));
	float lut_v = fma(uintBitsToFloat(0x3f7e0000u), ff, uintBitsToFloat(0x3b800000u));
	float lut_w = textureLod(sampler2D(image_3[4], samplers[4]), vec2(lut_u, lut_v), 0.0).w;
	return lut_w * ff;
}

// ---- Shared IES profile evaluation (Area + Punctual) ----

float eval_ies(vec3 Ldir, vec3 right_v, vec3 up_v, float cos_theta, uint ies_slice_u16) {
	float x = fma(right_v.z, Ldir.z, fma(right_v.y, Ldir.y, right_v.x * Ldir.x));
	float y = fma(up_v.z,    Ldir.z, fma(up_v.y,    Ldir.y, up_v.x    * Ldir.x));
	float ax = abs(x), ay = abs(y);
	float mx = gmax(ax, ay), mn = gmin(ax, ay);
	float a = rcp(mx) * mn;
	float s = a * a;
	float r = fma(uintBitsToFloat(0x3caaae29u), s, uintBitsToFloat(0xbdae5a36u));
	r = fma(r, s, uintBitsToFloat(0x3e3876e2u));
	r = fma(r, s, uintBitsToFloat(0xbea91cf3u));
	r = fma(r, s, uintBitsToFloat(0x3f7ff738u));
	float t = fma(-2.0, a * r, uintBitsToFloat(0x3fc90fdbu));
	float base = (ay < ax) ? t : 0.0;
	base += (y < 0.0) ? uintBitsToFloat(0xc0490fdbu) : 0.0;
	float ang = fma(r, a, base);
	if (gmin(-y, -x) < 0.0 && gmax(-y, -x) >= 0.0) ang = -ang;
	float u = uintBitsToFloat(0x3e22f983u) * ang;
	float v = fma(-0.5, cos_theta, 0.5);
	return textureLod(sampler2DArray(image_4[2], samplers[5]), vec3(u, v, float(ies_slice_u16)), 0.0).x;
}

// ---- Shared RDNA2 cube face + 8-per-cube -> 6-per-cube layer remap ----

vec3 cube_coord(vec3 d, float cube_idx_f) {
	float ax = abs(d.x), ay = abs(d.y), az = abs(d.z);
	bool z_dom = (az >= ax) && (az >= ay);
	bool y_dom = (ay >= ax);
	float face = z_dom ? (d.z < 0.0 ? 5.0 : 4.0)
	           : (y_dom ? (d.y < 0.0 ? 3.0 : 2.0)
	                    : (d.x < 0.0 ? 1.0 : 0.0));
	float sc = z_dom ? (d.z < 0.0 ? -d.x : d.x)
	         : (y_dom ? d.x
	                  : (d.x < 0.0 ? d.z : -d.z));
	float tc = z_dom ? -d.y
	         : (y_dom ? (d.y < 0.0 ? -d.z : d.z)
	                  : -d.y);
	float ma = z_dom ? (d.z * 2.0) : (y_dom ? (d.y * 2.0) : (d.x * 2.0));
	float inv_ma = rcp(abs(ma));
	float u = fma(sc, inv_ma, 1.5) - 1.0;
	float v = fma(tc, inv_ma, 1.5) - 1.0;
	float raw_layer = fma(cube_idx_f, 8.0, face);
	uint slice_u = uint(raw_layer);
	float layer = float(slice_u - ((slice_u >> 3u) << 1u));
	return vec3(u, v, layer);
}

// ---- Shared L2 Spherical Harmonics irradiance normalization ----

float eval_sh_norm(vec3 d, float sh0, float sh1, float sh2, float sh3, float sh4,
                   float sh5, float sh6, float sh7, float sh8, float gi_luma, bool clamp_max1) {
	float t0 = uintBitsToFloat(0x3f62dfcfu) * sh0;
	float t1 = fma(sh1 * d.y, uintBitsToFloat(0xbf82fc67u), t0);
	float t2 = fma(sh3 * d.x, uintBitsToFloat(0xbf82fc67u), t1);
	float t3 = fma((sh4 * d.x) * d.y, uintBitsToFloat(0x3f5bab79u), t2);
	float t4 = fma(sh6, uintBitsToFloat(0xbe7da73eu), t3);
	float x2_y2 = fma(d.y, -d.y, d.x * d.x);
	float t5 = fma(sh8 * x2_y2, uintBitsToFloat(0x3edbab79u), t4);
	float z0 = fma(d.z, uintBitsToFloat(0x3f3e3d6eu) * sh6, uintBitsToFloat(0x3f82fc67u) * sh2);
	float z1 = fma(fma(sh7, d.x, sh5 * d.y), uintBitsToFloat(0xbf5bab79u), z0);
	float sh_val = fma(z1, d.z, t5);
	float scale = rcp(gmax(uintBitsToFloat(0x33d6bf95u), sh_val)) * gi_luma;
	return clamp_max1 ? gmin(1.0, scale) : scale;
}

// ---- Cluster per-word bitmask helper ----

uint cluster_word_mask(uint word_base, uint lo_idx, uint hi_idx) {
	int start_bit = imed3(int(lo_idx - word_base), 0, 31);
	int count = 0;
	if (!(word_base + 32u <= lo_idx) && !(word_base > hi_idx)) {
		int end_bit = imed3(int(hi_idx - word_base), 0, 31);
		count = imed3(1 + end_bit - start_bit, 0, 32);
	}
	if (count == 32) return 0xffffffffu;
	return ((1u << uint(count)) - 1u) << uint(start_bit);
}

void main() {
	// Root guest BDA base pointers from push constants (vsharp.w[0..3])
	const uint64_t s0_base = uint64_t(vsharp.w[0] & ~3u) | (uint64_t(vsharp.w[1]) << 32ul);
	const uint64_t s2_base = uint64_t(vsharp.w[2] & ~3u) | (uint64_t(vsharp.w[3]) << 32ul);

	// Buffer byte/dword base offsets from push constants (vsharp.w[4..5])
	const uint off0_b = vsharp.w[4] & 255u;
	const uint off1_b = (vsharp.w[4] >> 8u) & 255u;
	const uint off2_dw = ((vsharp.w[4] >> 16u) & 255u) >> 2u;
	const uint off3_b = (vsharp.w[4] >> 24u) & 255u;
	const uint off3_dw = off3_b >> 2u;
	const uint off4_b = vsharp.w[5] & 255u;
	const uint off5_dw = ((vsharp.w[5] >> 8u) & 255u) >> 2u;

	bool alive = !gl_HelperInvocation;

	// =========================================================================
	// Section 1 (0x00000000 - 0x000003af): Distance fade, 2x2 dither cutout,
	// alpha texture & depth-peel occlusion test.
	// =========================================================================
	const uint  srt_fade_mode = SRTU(208u);
	const uint  srt_fade_sub  = SRTU(209u);
	const float srt_fade_a    = SRTF(210u);
	const float srt_fade_b    = SRTF(211u);
	const float tex_lod_bias  = SRTF(212u);

	float v8_depth = in_param_3.w * rcp(in_param_4.w);
	float v6_fade = 1.0;

	if (srt_fade_mode == 1u) {
		float lin_z = SRTF(214u) * rcp(v8_depth - SRTF(213u));
		float p0 = SRTF(215u), p1 = SRTF(216u), p2 = SRTF(217u), p3 = SRTF(218u);
		if (srt_fade_sub != 0u) {
			float f_tmp = 0.0;
			if (p2 <= lin_z) {
				f_tmp = sat(rcp(p3 - p2) * (lin_z - p2));
			} else if (p0 >= lin_z) {
				f_tmp = -sat(rcp(p0 - p1) * (lin_z - p1));
			}
			v6_fade = sat(0.5 * abs(f_tmp));
		} else {
			float f_tmp = 0.0;
			if (-p1 > -lin_z) {
				f_tmp = p0 * fma(-p2, rcp(lin_z - p1), 1.0);
			}
			v6_fade = sat(0.5 * abs(f_tmp));
		}
		v6_fade = sat(fma(rcp(srt_fade_a - srt_fade_b), v6_fade - srt_fade_a, 1.0));
	}

	float v11_dither_alpha = 1.0;
	if (!(SRTF(219u) >= 1.0)) {
		uint sx = cvtu(gl_FragCoord.x) & 127u;
		uint sy = cvtu(gl_FragCoord.y) & 127u;
		uint sz = uint(cvti(SRTF(220u))) & 63u;
		vec3 dither_uv = vec3(float(sx) * uintBitsToFloat(0x3c000000u),
		                      float(sy) * uintBitsToFloat(0x3c000000u),
		                      float(sz));
		float dither_tex = texture(sampler2DArray(image_4[0], samplers[0]), dither_uv, tex_lod_bias).x;
		v11_dither_alpha = sat(1.0 - SRTF(221u));
		float diff = v11_dither_alpha - dither_tex;
		float d_h = subgroupShuffle(diff, gl_SubgroupInvocationID ^ 1u);
		float d_d = subgroupShuffle(diff, gl_SubgroupInvocationID ^ 3u);
		float d_v = subgroupShuffle(diff, gl_SubgroupInvocationID ^ 2u);
		uint cnt = (0.0 > d_h ? 1u : 0u) + (0.0 > d_d ? 1u : 0u)
		         + (0.0 > d_v ? 1u : 0u) + (-dither_tex < -v11_dither_alpha ? 1u : 0u);
		if (cnt > 1u) alive = false;
		if (subgroupAll(!alive)) { discard; return; }
	}

	// UV selection & alpha cutout texture (image_3[0])
	bool use_uv1 = (SRTU(222u) != 0u);
	vec2 uv_alpha = vec2(SRTF(223u) * (use_uv1 ? in_param_6.z : in_param_6.x),
	                     SRTF(224u) * (use_uv1 ? in_param_6.w : in_param_6.y));
	float alpha_tex = texture(sampler2D(image_3[0], samplers[1]), uv_alpha, tex_lod_bias).x;
	float fade_clamped = sat(gmax(0.0, v6_fade));
	float v34_alpha = ((SRTF(225u) * alpha_tex) * fade_clamped) * v11_dither_alpha;
	float alpha_sat = sat(gmax(0.0, v34_alpha));

	float alpha_ref = (srt_fade_mode == 2u) ? SRTF(227u) : SRTF(226u);
	float peel_a = SRTF(228u), peel_b = SRTF(229u), peel_mode = SRTF(230u), peel_bias = SRTF(231u);
	float v35_peel = 1.0;

	if (1.0 != peel_mode) {
		if ((uintBitsToFloat(0x3727c5acu) + alpha_ref) < alpha_sat) {
			alive = false;
		}
		if (subgroupAll(!alive)) { discard; return; }
	} else {
		float thresh = sat(uintBitsToFloat(0x3e4ccccdu) + alpha_ref);
		if (thresh < alpha_sat) alive = false;
		if (subgroupAll(!alive)) { discard; return; }
		vec2 peel_uv = vec2(fma(gl_FragCoord.x, SRTF(232u), -peel_a),
		                    fma(gl_FragCoord.y, SRTF(233u), -peel_b));
		v35_peel = sampleDref(sampler2D(image_24[0], samplers[2]), peel_uv, peel_bias + v8_depth);
		if (0.0 >= v35_peel) alive = false;
		if (subgroupAll(!alive)) { discard; return; }
		float ramp = sat(rcp(thresh - alpha_ref) * (v34_alpha - alpha_ref));
		v35_peel = fma(v35_peel, -ramp, v35_peel);
	}

	// =========================================================================
	// Section 2 (0x000003b0 - 0x000009f7): Sun normal, camera-relative pos,
	// cascaded sun PCF shadows (image_24[1], image_24[2]), cluster index.
	// =========================================================================
	vec3 sun_col = vec3(SRTF(234u), SRTF(235u), SRTF(236u));
	vec3 sun_dir = vec3(SRTF(237u), SRTF(238u), SRTF(242u));
	vec3 cam_pos = vec3(SRTF(239u), SRTF(240u), SRTF(241u));
	vec3 wpos = in_param_2.xyz;
	vec3 rel_pos = wpos - cam_pos; // v40, v39, v38

	vec3 n_raw = vec3(in_param_3.z, in_param_4.z, in_param_5.z);
	float n_inv_len = rsq(fma(n_raw.z, n_raw.z, fma(n_raw.y, n_raw.y, n_raw.x * n_raw.x)));
	vec3 N_geom = n_raw * n_inv_len; // v45, v43, v44

	bool has_sun = (0.0 < gmax3(sun_col.z, sun_col.x, sun_col.y));
	float sun_bias_flag = SRTF(245u);
	float sun_bias_val  = SRTF(246u);
	float local_bias_flag = SRTF(243u);
	float local_bias_val  = SRTF(244u);

	float sun_shadow = 1.0; // v46

	if (has_sun) {
		uint casc_cnt = SRTU(247u);
		uint casc_start = SRTU(248u);
		bool found_casc = false;
		float casc_idx_f = 0.0;
		float c_u = 0.0, c_v = 0.0, c_z = 0.0;

		if (casc_cnt != 0u) {
			casc_idx_f = float(casc_start);
			for (uint ci = casc_start; ci < casc_cnt; ++ci) {
				float cm[12];
				bda_load_f32x12(s2_base + 192ul + uint64_t(ci << 6u), cm);
				float u = fma(cm[0], rel_pos.x, fma(cm[1], rel_pos.y, fma(cm[2],  rel_pos.z, cm[3])));
				float v = fma(cm[4], rel_pos.x, fma(cm[5], rel_pos.y, fma(cm[6],  rel_pos.z, cm[7])));
				float z = fma(cm[8], rel_pos.x, fma(cm[9], rel_pos.y, fma(cm[10], rel_pos.z, cm[11])));
				c_u = u; c_v = v; c_z = z;
				found_casc = true;
				float edge = gmin3(1.0 - gmax(u, v), gmin(u, v), z);
				if (uintBitsToFloat(0x37800080u) < edge) {
					break;
				}
				casc_idx_f = casc_idx_f + 1.0;
			}
		}

		bool need_sec_shadow = true;
		if (found_casc) {
			if (sun_bias_flag != 0.0) {
				float ndotl_s = fma(sun_dir.y, N_geom.y, sun_dir.x * N_geom.x);
				float bias = (ndotl_s > (-N_geom.z * sun_dir.z)) ? -sun_bias_val : sun_bias_val;
				uint ci_u = cvtu(casc_idx_f);
				float z_scale = bda_load_f32(s2_base + 232ul + uint64_t(ci_u << 6u));
				c_z = z_scale * fma(c_z, rcp(z_scale), -bias);
			}
			float csm_inv_ts = SRTF(249u);
			float csm_ts     = SRTF(250u);
			uint  csm_limit  = SRTU(251u);
			uint  csm_ksize  = SRTU(252u);
			uint  csm_koff   = SRTU(253u);
			uint  csm_kstr   = SRTU(254u);
			float pcf_res = eval_pcf(1u, s0_base, c_u, c_v, c_z, csm_ts, csm_inv_ts, csm_ksize, csm_koff, csm_kstr);
			sun_shadow = sat(gmax(0.0, pcf_res));
			need_sec_shadow = (casc_idx_f >= float(csm_limit));
		}

		uint sec_en = SRTU(255u);
		if (sec_en > 0u && need_sec_shadow) {
			uint sec_ksize = SRTU(256u);
			uint sec_koff  = SRTU(257u);
			uint sec_kstr  = SRTU(258u);
			float sec_inv_ts = SRTF(259u);
			float sec_ts     = SRTF(260u);
			float u = fma(SRTF(261u), rel_pos.x, fma(SRTF(262u), rel_pos.y, fma(SRTF(263u), rel_pos.z, SRTF(264u))));
			float v = fma(SRTF(265u), rel_pos.x, fma(SRTF(266u), rel_pos.y, fma(SRTF(267u), rel_pos.z, SRTF(268u))));
			float z = fma(SRTF(269u), rel_pos.x, fma(SRTF(270u), rel_pos.y, fma(SRTF(271u), rel_pos.z, SRTF(272u))));
			float edge = gmin3(1.0 - gmax(u, v), gmin(u, v), z);
			if (0.0 < edge) {
				float pcf2 = eval_pcf(2u, s0_base, u, v, z, sec_ts, sec_inv_ts, sec_ksize, sec_koff, sec_kstr);
				sun_shadow = gmin3(1.0, sun_shadow, gmax(0.0, pcf2));
			}
		}
	}

	// Cluster grid index calculation (0x00000958 - 0x000009f7)
	uint num_lights = SRTU(273u);
	uint num_probes = SRTU(274u);
	uint cluster_stride = SRTU(275u);
	uint probe_word_off = SRTU(276u);
	uint cluster_idx = 0u;   // v63
	uint cluster_word = 0u;  // v54
	uint probe_cluster_off = 0u; // s30

	if (num_lights + num_probes > 0u) {
		float c_z_scale = SRTF(277u);
		float c_z_sub   = SRTF(278u);
		uint  c_grid_x  = SRTU(279u);
		probe_cluster_off = SRTU(280u);
		float c_x_scale = SRTF(281u);
		float c_y_scale = SRTF(282u);
		float c_x_bias  = SRTF(283u);
		float c_y_bias  = SRTF(284u);
		float c_z_mul   = SRTF(285u);
		float c_z_bias  = SRTF(286u);
		uint  c_bfe_w   = SRTU(287u) & 31u;
		uint  c_bfe_o   = SRTU(288u) & 31u;

		uint gx = cvtu(fma(c_x_scale, gl_FragCoord.x, c_x_bias));
		uint gy = cvtu(fma(gl_FragCoord.y, c_y_scale, c_y_bias));
		float z_f = fma(c_z_scale * c_z_mul, rcp(gl_FragCoord.z - c_z_sub), c_z_bias);
		uint z_h = packHalf2x16(vec2(z_f, 0.0)) & 0xffffu;
		cluster_idx = bitfieldExtract(z_h, int(c_bfe_o), int(min(c_bfe_w, 32u - c_bfe_o)));
		cluster_word = cluster_stride * (gx + c_grid_x * gy);
	}

	// =========================================================================
	// Section 3 (0x000009f8 - 0x00000f2c): Material textures (image_3[1..4]),
	// tangent-to-world normal, HSV albedo tint, roughness, DFG LUT.
	// =========================================================================
	vec2 uv_mat1 = vec2(SRTF(289u) * in_param_6.x, SRTF(290u) * in_param_6.y);
	vec2 uv_mat2 = vec2(SRTF(291u) * in_param_6.x, SRTF(292u) * in_param_6.y);
	vec2 uv_mat3 = vec2(SRTF(293u) * in_param_6.x, SRTF(294u) * in_param_6.y);

	vec4 tex1 = texture(sampler2D(image_3[1], samplers[1]), uv_mat1, tex_lod_bias);
	vec2 tex2 = texture(sampler2D(image_3[2], samplers[1]), uv_mat2, tex_lod_bias).xy;
	vec3 tex3 = texture(sampler2D(image_3[3], samplers[1]), uv_mat3, tex_lod_bias).xyz;

	// Tangent-space normal from in_param_0 -> world space via TBN
	vec4 n_ts_raw = fma(vec4(2.0), in_param_0, vec4(-1.0));
	float n_ts_inv = rsq(fma(n_ts_raw.w, n_ts_raw.w,
	                     fma(n_ts_raw.z, n_ts_raw.z,
	                     fma(n_ts_raw.y, n_ts_raw.y, n_ts_raw.x * n_ts_raw.x))));
	vec3 n_ts = n_ts_raw.xyz * n_ts_inv;

	vec3 tbn_x = vec3(in_param_3.x, in_param_4.x, in_param_5.x);
	vec3 tbn_y = vec3(in_param_3.y, in_param_4.y, in_param_5.y);
	vec3 nw_raw = fma(vec3(n_ts.z), n_raw, fma(vec3(n_ts.y), tbn_y, tbn_x * n_ts.x));
	vec3 N_strand = nw_raw * rsq(fma(nw_raw.z, nw_raw.z, fma(nw_raw.y, nw_raw.y, nw_raw.x * nw_raw.x)));

	// View vector V = normalize(cam_pos - wpos)
	vec3 v_raw = cam_pos - wpos;
	vec3 V = v_raw * rsq(fma(v_raw.z, v_raw.z, fma(v_raw.y, v_raw.y, v_raw.x * v_raw.x))); // v65, v66, v64

	// Anisotropic / strand shading normal: N_aniso = normalize(cross(N_strand, cross(N_strand, V)))
	vec3 c1 = vec3(
		fma(N_strand.z, V.x, (-V.z) * N_strand.x),
		fma(N_strand.y, V.z, (-V.y) * N_strand.z),
		fma(N_strand.x, V.y, (-V.x) * N_strand.y)
	);
	vec3 c2 = vec3(
		fma(N_strand.y, -c1.z, N_strand.z * c1.x),
		fma(N_strand.z, -c1.y, N_strand.x * c1.z),
		fma(N_strand.x, -c1.x, N_strand.y * c1.y)
	);
	vec3 N_aniso = c2 * rsq(fma(c2.z, c2.z, fma(c2.y, c2.y, c2.x * c2.x))); // v58, v59, v60
	float NdotV_raw = fma(V.z, N_aniso.z, fma(N_aniso.y, V.y, V.x * N_aniso.x));
	float NdotV = sat(gmax(0.0, NdotV_raw)); // v61

	// Material constants (srt[295..315])
	float mat_r_max   = SRTF(295u);
	float mat_sat_b   = SRTF(296u);
	float mat_r_min   = SRTF(297u);
	bool  use_dye     = (SRTU(298u) != 0u);
	float mat_tint_d  = SRTF(299u);
	float mat_tint_b  = SRTF(300u);
	float mat_alb_b   = SRTF(301u);
	float mat_alb_r   = SRTF(302u);
	float mat_alb_g   = SRTF(303u);
	float mat_luma_d  = SRTF(304u);
	float mat_dye_b0  = SRTF(305u);
	float mat_dye_r0  = SRTF(306u);
	float mat_dye_g0  = SRTF(307u);
	float mat_dye_b1  = SRTF(308u);
	float mat_dye_r1  = SRTF(309u);
	float mat_dye_g1  = SRTF(310u);
	float mat_ao_str  = SRTF(311u);
	float mat_dye_mix = SRTF(312u);
	float sun_diff_k  = SRTF(313u);
	float lt_diff_k0  = SRTF(314u);
	float lt_diff_k1  = SRTF(315u);

	float inv_tint_d = rcp(mat_tint_d);
	float inv_luma_d = rcp(mat_luma_d);
	float sat_scale = 1.0 + mat_sat_b;

	// Roughness (overlay blend of tex1.w and tex2.y)
	float r_blend = (0.0 > tex2.y)
	              ? ((tex2.y * tex1.w) * 2.0)
	              : fma(1.0 - tex2.y, fma(2.0, tex1.w, -2.0), 1.0);
	float rough_lin = gmin(uintBitsToFloat(0x3f5c28f6u), fma(r_blend, mat_r_max - mat_r_min, mat_r_min));
	float rough = sat(1.0 - rough_lin); // v53
	float rough_sq = rough * rough;     // v62

	// Sample DFG LUT (image_3[4])
	vec3 dfg = textureLod(sampler2D(image_3[4], samplers[4]), vec2(NdotV, rough_sq), 0.0).xyz;
	float dfg_r = dfg.x, dfg_g = dfg.y, dfg_b = dfg.z;

	// Base albedo + AO/luma modulation
	float luma = fma(tex1.z, uintBitsToFloat(0x3de978d5u),
	             fma(tex1.y, uintBitsToFloat(0x3f1645a2u), uintBitsToFloat(0x3e991687u) * tex1.x));
	float luma_k = sat(inv_luma_d * luma);
	float ao_inv = 1.0 - tex2.x;
	float ao_k   = mat_ao_str * tex2.x;
	vec3 alb_base = vec3(
		fma(ao_k, (tex1.x * (mat_alb_r + ao_inv)) * luma_k, tex1.x * (mat_alb_r + ao_inv)),
		fma(ao_k, (tex1.y * (mat_alb_g + ao_inv)) * luma_k, tex1.y * (mat_alb_g + ao_inv)),
		fma(ao_k, (tex1.z * (mat_alb_b + ao_inv)) * luma_k, tex1.z * (mat_alb_b + ao_inv))
	);

	// Optional dye / HSV re-tinting
	vec3 tint_s = vec3(sat(fma(tex1.x, inv_tint_d, mat_tint_b)) - 1.0,
	                   sat(fma(tex1.y, inv_tint_d, mat_tint_b)) - 1.0,
	                   sat(fma(tex1.z, inv_tint_d, mat_tint_b)) - 1.0);
	float mask_sum = (tex3.x + tex3.y) + tex3.z;
	vec3 m_norm = (1.0 < mask_sum) ? (tex3 * rcp(mask_sum)) : tex3;
	float m_yz = fma(m_norm.z, uintBitsToFloat(0x3f4ccccdu), m_norm.y);
	vec3 dye_c = vec3(
		sat(fma(mat_dye_r1, m_yz, mat_dye_r0 * m_norm.x)),
		sat(fma(mat_dye_g1, m_yz, mat_dye_g0 * m_norm.x)),
		sat(fma(mat_dye_b1, m_yz, mat_dye_b0 * m_norm.x))
	);
	dye_c = fma(mat_dye_mix * dye_c, tint_s, dye_c);

	// RGB -> HSV -> saturation boost -> RGB (0x00000e0c - 0x00000ef8)
	float gb_max = gmax(dye_c.y, dye_c.z);
	float gb_min = gmin(dye_c.y, dye_c.z);
	float c_min  = gmin(gb_min, gmin(dye_c.x, gb_max));
	float c_max  = gmax(dye_c.x, gb_max);
	float p_z = (dye_c.y < dye_c.z) ? -1.0 : 0.0;
	float p_w = (dye_c.y < dye_c.z) ? uintBitsToFloat(0x3f2aaaabu) : uintBitsToFloat(0xbeaaaaabu);
	float h_off = (dye_c.x < gb_max) ? p_w : p_z;
	float delta = c_max - c_min;
	float h_den = fma(6.0, delta, uintBitsToFloat(0x3727c5acu));
	float h = fma(gmin(dye_c.x, gb_max) - gb_min, rcp(h_den), h_off);
	float s_val = rcp(uintBitsToFloat(0x3727c5acu) + c_max) * delta;
	float s_adj = (uintBitsToFloat(0x3c23d70au) < s_val) ? sat(s_val * sat_scale) : 0.0;
	float sv = s_adj * c_max;
	float ah = abs(h);
	vec3 hsv_rgb = vec3(
		fma(sv, sat(abs(fma(6.0, ah, -3.0)) - 1.0) - 1.0, c_max),
		fma(sv, sat(2.0 - abs(fma(6.0, ah, -2.0))) - 1.0, c_max),
		fma(sv, sat(2.0 - abs(fma(6.0, ah, -4.0))) - 1.0, c_max)
	);

	vec3 albedo = use_dye ? hsv_rgb : alb_base;
	albedo = vec3(sat(gmax(0.0, albedo.x)), sat(gmax(0.0, albedo.y)), sat(gmax(0.0, albedo.z))); // v55, v57, v56
	float dfg_spec = fma(dfg_r - dfg_g, uintBitsToFloat(0x3d542e15u), dfg_g); // v17

	// Lighting accumulators: spec_acc (v49=R, v51=G, v47=B), diff_acc (v50=R, v52=G, v48=B)
	precise vec3 spec_acc = vec3(0.0);
	precise vec3 diff_acc = vec3(0.0);

	// =========================================================================
	// Section 4 (0x00000f30 - 0x00004313): Clustered local lights loop
	// (LTC Area lights: Sphere, Quad/Tube, Disk, Rect + Punctual Point/Spot)
	// =========================================================================
	if (num_lights > 0u) {
		uint c_hdr = LD(0, BIDX(cluster_idx * 4u + off0_b, off0_b));
		uint lo_lt = c_hdr & 0xffffu;
		uint hi_lt = c_hdr >> 16u;

		float ltc_u = sat(fma(uintBitsToFloat(0x3f7c0000u), rough, uintBitsToFloat(0x3c000000u)));
		float ltc_v = sat(fma(uintBitsToFloat(0x3f7c0000u), fsqrt(sat(1.0 - NdotV)), uintBitsToFloat(0x3c000000u)));
		vec4 ltc_m_spec = textureLod(sampler2DArray(image_4[1], samplers[4]), vec3(ltc_u, ltc_v, 1.0), 0.0);
		vec4 ltc_m_diff = textureLod(sampler2DArray(image_4[1], samplers[4]), vec3(ltc_u, ltc_v, 0.0), 0.0);

		// Orthonormal basis (T1, T2, N_geom) for LTC
		vec3 t1_raw = fma(-N_geom, vec3(NdotV), V);
		vec3 T1 = t1_raw * rsq(fma(t1_raw.z, t1_raw.z, fma(t1_raw.y, t1_raw.y, t1_raw.x * t1_raw.x))); // v27, v26, v25
		vec3 T2 = vec3(
			fma(-N_geom.z, T1.y, N_geom.y * T1.z),
			fma(-N_geom.x, T1.z, N_geom.z * T1.x),
			fma(-N_geom.y, T1.x, N_geom.x * T1.y)
		); // v31, v33, v32

		// Diffuse tint weights (v22..v24 = shadowed, v28..v30 = unshadowed)
		vec3 alb_t = vec3(
			sat(fma(uintBitsToFloat(0x3a030000u), albedo.x, uintBitsToFloat(0x3f7fe5cau))) - 1.0,
			sat(fma(uintBitsToFloat(0x3a030000u), albedo.y, uintBitsToFloat(0x3f7fe5cau))) - 1.0,
			sat(fma(uintBitsToFloat(0x3a030000u), albedo.z, uintBitsToFloat(0x3f7fe5cau))) - 1.0
		);
		vec3 diff_w_sh = fma(vec3(lt_diff_k1), alb_t, vec3(1.0)); // v22, v23, v24
		vec3 diff_w_un = fma(vec3(lt_diff_k0), alb_t, vec3(1.0)); // v28, v29, v30
		float rough_diff_scale = fma(uintBitsToFloat(0xbeaced5au), rough, 1.0); // v67

		uint  loc_ksize = SRTU(316u);
		uint  loc_koff  = SRTU(317u);
		uint  loc_kstr  = SRTU(318u);
		float loc_inv_ts = SRTF(319u);
		float loc_ts     = SRTF(320u);

		uint max_word = subgroupMax(alive ? hi_lt : 0u) >> 5u;
		uint min_word = subgroupMin(alive ? lo_lt : 0xffffffffu) >> 5u;

		for (uint w = min_word; w <= max_word; ++w) {
			uint word_base = w << 5u;
			uint lane_mask = cluster_word_mask(word_base, lo_lt, hi_lt);
			uint bits = LD(1, BIDX((w + cluster_word) * 4u + off1_b, off1_b)) & lane_mask;
			uint wave_mask = subgroupOr(alive ? bits : 0u);

			while (wave_mask != 0u) {
				uint bit = uint(findLSB(wave_mask));
				wave_mask &= (wave_mask - 1u);
				uint lt_idx = bit + word_base;
				uint lb = (lt_idx << 5u) + off2_dw; // 128 bytes = 32 dwords per light

				vec3  l_pos   = vec3(LDF(2, lb + 0u), LDF(2, lb + 1u), LDF(2, lb + 2u));
				float l_invr2 = LDF(2, lb + 3u);
				vec3  l_col   = vec3(LDF(2, lb + 4u), LDF(2, lb + 5u), LDF(2, lb + 6u));
				float l_rad2  = LDF(2, lb + 7u);
				uint  l_flags = LD(2, lb + 8u);
				float l_spot0 = LDF(2, lb + 9u);
				float l_spot1 = LDF(2, lb + 10u);
				uint  l_shidx = LD(2, lb + 11u);
				vec3  l_dir   = vec3(LDF(2, lb + 12u), LDF(2, lb + 13u), LDF(2, lb + 14u));
				vec3  l_ax1   = vec3(LDF(2, lb + 16u), LDF(2, lb + 17u), LDF(2, lb + 18u));
				vec3  l_ax2   = vec3(LDF(2, lb + 20u), LDF(2, lb + 21u), LDF(2, lb + 22u));

				uint l_kind = bitfieldExtract(l_flags, 19, 3);

				if (l_kind == 1u) {
					// ---- Area Light ----
					uint l_sub = bitfieldExtract(l_flags, 14, 3);
					float l_sz1 = LDF(2, lb + 15u);
					vec3 to_l = l_pos - rel_pos;
					float d2 = fma(to_l.z, to_l.z, fma(to_l.y, to_l.y, to_l.x * to_l.x));
					float inv_d = rsq(d2);
					vec3 Ldir = to_l * inv_d;

					vec3 a_spec = vec3(0.0);
					vec3 a_diff = vec3(0.0);
					bool a_lit = false;

					if (l_sub == 0u) {
						// Subtype 0: Sphere area light (0x00003740)
						float r2_s = l_sz1 * l_sz1;
						float x_r = l_invr2 * d2;
						float att = sat(fma(-x_r, x_r, 1.0));
						att = att * att;
						float den = gmax(r2_s, l_rad2 + d2);
						float sin2 = rcp(den) * r2_s;
						float ndl = fma(Ldir.z, N_geom.z, fma(Ldir.y, N_geom.y, N_geom.x * Ldir.x));
						float p_a = fma(uintBitsToFloat(0xc127b95cu), sin2, uintBitsToFloat(0x41921235u));
						float p_b = fma(p_a, sin2, uintBitsToFloat(0xc13b5fedu));
						float p_c = fma(p_b, sin2, uintBitsToFloat(0x409fee81u));
						float p_k = ndl * fma(uintBitsToFloat(0xbf30c99eu), sin2, uintBitsToFloat(0x3f0f4450u));
						float half_ndl = fma(0.5, ndl, 0.5);
						float ex = fexp2(flog2(abs(half_ndl)) * p_c);
						float sph = gmax(sat(gmax(0.0, ndl)), fma(half_ndl - ex, p_k, ex));
						float irr = (att * sin2) * sph;
						a_lit = (0.0 < irr);
						if (a_lit && ((l_flags & 32u) != 0u)) {
							float s_pi = uintBitsToFloat(0x40490fdbu) * irr;
							a_diff = (l_col * s_pi) * rough_diff_scale;
						}
					} else if (l_sub == 2u || l_sub == 5u) {
						// Subtype 2 (Tube billboard quad) / Subtype 5 (Rectangle quad)
						float l_sz2 = LDF(2, lb + 19u);
						float x_r = l_invr2 * d2;
						float att = sat(fma(-x_r, x_r, 1.0));
						att = att * att;
						bool pass = (0.0 < att);
						vec3 p0, p1, p2, p3;

						if (l_sub == 2u) {
							vec3 seg = l_sz2 * l_ax2;
							vec3 e0 = fma(vec3(-0.5), seg, l_pos);
							vec3 seg_d = fma(vec3(0.5), seg, l_pos - e0);
							vec3 v_e0 = rel_pos - e0;
							float t_seg = rcp(fma(seg_d.z, seg_d.z, fma(seg_d.y, seg_d.y, seg_d.x * seg_d.x)))
							            * fma(v_e0.z, seg_d.z, fma(v_e0.y, seg_d.y, seg_d.x * v_e0.x));
							vec3 near_v = fma(seg_d, vec3(sat(gmax(0.0, t_seg))), e0 - rel_pos);
							float n_inv = rsq(fma(near_v.z, near_v.z, fma(near_v.y, near_v.y, near_v.x * near_v.x)));
							float ndl_n = n_inv * fma(N_geom.y, near_v.y, near_v.x * N_geom.x);
							bool facing = ndl_n > ((n_inv * (-near_v.z)) * N_geom.z);
							pass = pass && facing;
							if (pass) {
								vec3 mid_v = fma(vec3(t_seg), seg_d, e0 - rel_pos);
								float m_inv = rsq(fma(mid_v.z, mid_v.z, fma(mid_v.y, mid_v.y, mid_v.x * mid_v.x)));
								vec3 dir_m = (-mid_v) * m_inv;
								vec3 side = vec3(
									fma(-l_ax2.z, dir_m.y, l_ax2.y * dir_m.z),
									fma(-l_ax2.x, dir_m.z, l_ax2.z * dir_m.x),
									fma(-l_ax2.y, dir_m.x, l_ax2.x * dir_m.y)
								);
								float hw = 0.5 * l_sz1, hl = 0.5 * l_sz2;
								vec3 c_m = fma(-l_ax2, vec3(hl), l_pos);
								vec3 c_p = fma( l_ax2, vec3(hl), l_pos);
								vec3 s_m = fma(-side, vec3(hw), -rel_pos);
								vec3 s_p = fma( side, vec3(hw), -rel_pos);
								p0 = s_m + c_m;
								p1 = s_m + c_p;
								p2 = s_p + c_p;
								p3 = s_p + c_m;
							}
						} else {
							if (pass) {
								float hw = 0.5 * l_sz1, hl = 0.5 * l_sz2;
								vec3 c_m = fma(-l_ax2, vec3(hw), l_pos);
								vec3 c_p = fma( l_ax2, vec3(hw), l_pos);
								vec3 s_m = fma(-l_ax1, vec3(hl), -rel_pos);
								vec3 s_p = fma( l_ax1, vec3(hl), -rel_pos);
								p0 = s_m + c_m;
								p1 = s_m + c_p;
								p2 = s_p + c_p;
								p3 = s_p + c_m;
							}
						}

						a_lit = pass;
						if (pass) {
							vec3 t0 = vec3(fma(T1.z, p0.z, fma(p0.y, T1.y, T1.x * p0.x)),
							               fma(T2.z, p0.z, fma(p0.y, T2.y, T2.x * p0.x)),
							               fma(N_geom.z, p0.z, fma(p0.y, N_geom.y, N_geom.x * p0.x)));
							vec3 t1 = vec3(fma(T1.z, p1.z, fma(p1.y, T1.y, T1.x * p1.x)),
							               fma(T2.z, p1.z, fma(p1.y, T2.y, T2.x * p1.x)),
							               fma(N_geom.z, p1.z, fma(p1.y, N_geom.y, N_geom.x * p1.x)));
							vec3 t2 = vec3(fma(T1.z, p2.z, fma(p2.y, T1.y, T1.x * p2.x)),
							               fma(T2.z, p2.z, fma(p2.y, T2.y, T2.x * p2.x)),
							               fma(N_geom.z, p2.z, fma(p2.y, N_geom.y, N_geom.x * p2.x)));
							vec3 t3 = vec3(fma(T1.z, p3.z, fma(p3.y, T1.y, T1.x * p3.x)),
							               fma(T2.z, p3.z, fma(p3.y, T2.y, T2.x * p3.x)),
							               fma(N_geom.z, p3.z, fma(p3.y, N_geom.y, N_geom.x * p3.x)));
							float f_spec = dfg_spec * ltc_quad_eval(t0, t1, t2, t3, ltc_m_spec);
							float f_diff = dfg_b    * ltc_quad_eval(t0, t1, t2, t3, ltc_m_diff);
							vec3 c_pi = uintBitsToFloat(0x40490fdbu) * (l_col * att);
							if ((l_flags & 64u) != 0u) a_spec = f_spec * c_pi;
							if ((l_flags & 32u) != 0u) a_diff = f_diff * c_pi;
						}
					} else if (l_sub == 4u) {
						// Subtype 4: Disk / Ellipsoid area light (0x00001ec8)
						vec3 l_cone_pos = vec3(LDF(2, lb + 24u), LDF(2, lb + 25u), LDF(2, lb + 26u));
						vec3 dv = l_cone_pos - rel_pos;
						float dv2 = fma(dv.z, dv.z, fma(dv.y, dv.y, dv.x * dv.x));
						float spot_c = sat(fma(l_spot0 * rsq(dv2),
						                       fma(l_dir.z, dv.z, fma(l_dir.y, dv.y, l_dir.x * dv.x)),
						                       l_spot1));
						float x_r = l_invr2 * d2;
						float att = sat(fma(-x_r, x_r, 1.0)) * spot_c;
						att = att * att;
						a_lit = (0.0 < att);
						if (a_lit) {
							vec3 q0 = fma(vec3(-l_sz1), l_ax1, fma(vec3(-l_sz1), l_ax2, to_l));
							vec3 cp = fma(vec3( l_sz1), l_ax2, l_pos);
							vec3 q1 = fma(vec3(-l_sz1), l_ax1, -rel_pos) + cp;
							vec3 q2 = fma(vec3( l_sz1), l_ax1, -rel_pos) + cp;
							vec3 t0 = vec3(fma(T1.z, q0.z, fma(q0.y, T1.y, T1.x * q0.x)),
							               fma(T2.z, q0.z, fma(q0.y, T2.y, T2.x * q0.x)),
							               fma(N_geom.z, q0.z, fma(q0.y, N_geom.y, N_geom.x * q0.x)));
							vec3 t1 = vec3(fma(T1.z, q1.z, fma(q1.y, T1.y, T1.x * q1.x)),
							               fma(T2.z, q1.z, fma(q1.y, T2.y, T2.x * q1.x)),
							               fma(N_geom.z, q1.z, fma(q1.y, N_geom.y, N_geom.x * q1.x)));
							vec3 t2 = vec3(fma(T1.z, q2.z, fma(q2.y, T1.y, T1.x * q2.x)),
							               fma(T2.z, q2.z, fma(q2.y, T2.y, T2.x * q2.x)),
							               fma(N_geom.z, q2.z, fma(q2.y, N_geom.y, N_geom.x * q2.x)));
							vec3 V1_t = (t1 - t0) * 0.5;
							vec3 V2_t = (t1 - t2) * 0.5;
							vec3 C_t  = (t0 + t2) * 0.5;
							float f_spec = dfg_spec * ltc_disk_eval(C_t, V1_t, V2_t, ltc_m_spec);
							float f_diff = dfg_b    * ltc_disk_eval(C_t, V1_t, V2_t, ltc_m_diff);
							vec3 c_pi = uintBitsToFloat(0x40490fdbu) * (l_col * att);
							if ((l_flags & 64u) != 0u) a_spec = f_spec * c_pi;
							if ((l_flags & 32u) != 0u) a_diff = f_diff * c_pi;
						}
					}

					// Shared Area Light IES + Shadow (0x0000386c - 0x00003cd4)
					float vis = 1.0;
					vec3 diff_term = a_diff * diff_w_un;
					if ((l_flags & 256u) != 0u) {
						uint sb = (l_shidx * 52u) + off3_dw; // 208 bytes = 52 dwords
						if (a_lit && ((l_flags & 16u) != 0u)) {
							float cos_t = fma(l_dir.z, Ldir.z, fma(l_dir.y, Ldir.y, l_dir.x * Ldir.x));
							uint ies_id = LD(3, sb + 17u) & 0xffffu;
							vis = eval_ies(Ldir, l_ax1, l_ax2, cos_t, ies_id);
						}
						uint sh_mode = bitfieldExtract(l_flags, 11, 2);
						if (a_lit && sh_mode != 0u) {
							float cos_t = fma(l_dir.z, Ldir.z, fma(l_dir.y, Ldir.y, l_dir.x * Ldir.x));
							float sh_fade = sat(fma(LDF(3, sb + 20u), cos_t, LDF(3, sb + 21u)));
							sh_fade = sh_fade * sh_fade;
							if (0.0 < sh_fade) {
								float su, sv, sz, face_f = 0.0;
								float z_w = 1.0;
								bool in_frustum = true;
								if (sh_mode != 2u) {
									float m20 = LDF(3, sb + 8u),  m21 = LDF(3, sb + 9u),  m22 = LDF(3, sb + 10u), m23 = LDF(3, sb + 11u);
									float m30 = LDF(3, sb + 12u), m31 = LDF(3, sb + 13u), m32 = LDF(3, sb + 14u), m33 = LDF(3, sb + 15u);
									float m00 = LDF(3, sb + 0u),  m01 = LDF(3, sb + 1u),  m02 = LDF(3, sb + 2u),  m03 = LDF(3, sb + 3u);
									float m10 = LDF(3, sb + 4u),  m11 = LDF(3, sb + 5u),  m12 = LDF(3, sb + 6u),  m13 = LDF(3, sb + 7u);
									float cz = fma(m20, rel_pos.x, fma(m21, rel_pos.y, fma(m22, rel_pos.z, m23)));
									z_w = fma(m30, rel_pos.x, fma(m31, rel_pos.y, fma(m32, rel_pos.z, m33)));
									float cx = fma(m00, rel_pos.x, fma(m01, rel_pos.y, fma(m02, rel_pos.z, m03)));
									float cy = fma(m10, rel_pos.x, fma(m11, rel_pos.y, fma(m12, rel_pos.z, m13)));
									float iw = rcp(z_w);
									su = iw * cx;
									sv = (-cy) * iw;
									sz = iw * cz;
									in_frustum = (1.0 >= gmax3(fma(-iw, cz, 1.0), abs(su), abs(sv)));
								} else {
									float ax = abs(to_l.x), ay = abs(to_l.y), az = abs(to_l.z);
									bool zd = (az >= ax) && (az >= ay);
									bool yd = (ay >= ax);
									face_f = zd ? (to_l.z < 0.0 ? 5.0 : 4.0)
									       : (yd ? (to_l.y < 0.0 ? 3.0 : 2.0)
									             : (to_l.x < 0.0 ? 1.0 : 0.0));
									float sc = zd ? (to_l.z < 0.0 ? -to_l.x : to_l.x)
									         : (yd ? to_l.x : (to_l.x < 0.0 ? to_l.z : -to_l.z));
									float tc = zd ? -to_l.y
									         : (yd ? (to_l.y < 0.0 ? -to_l.z : to_l.z) : -to_l.y);
									float ma = zd ? (to_l.z * 2.0) : (yd ? (to_l.y * 2.0) : (to_l.x * 2.0));
									float half_ma = 0.5 * abs(ma);
									float inv_hm = rcp(half_ma);
									sz = inv_hm * fma(-half_ma, LDF(3, sb + 10u), LDF(3, sb + 11u));
									su = (-sc) * inv_hm;
									sv = (-tc) * inv_hm;
								}
								uint face_u = cvtu(face_f);
								float sc_u = LDF(3, sb + 50u);
								float sc_v = LDF(3, sb + 51u);
								uint tile_byte = l_shidx * 208u + (face_u << 4u) + 96u + off3_b;
								float tile_u = uintBitsToFloat(LD(3, BIDX(tile_byte, off3_b)));
								float tile_v = uintBitsToFloat(LD(3, BIDX(tile_byte + 4u, off3_b)));
								float au = fma(su, sc_u, tile_u);
								float av = fma(sc_v, sv, tile_v);
								float pcf_s = eval_pcf(3u, s0_base, au, av, sz, loc_ts, loc_inv_ts, loc_ksize, loc_koff, loc_kstr);
								float s_val = (in_frustum && (0.0 <= z_w)) ? sat(gmax(0.0, pcf_s)) : 1.0;
								float sh_str = LDF(3, sb + 19u);
								float s_adj = fma(sh_str, s_val - 1.0, 1.0) - 1.0;
								vis = fma(s_adj, vis * sh_fade, vis);
							}
						}
						diff_term = a_diff * diff_w_sh;
					}
					spec_acc = fma(a_spec, vec3(vis), spec_acc);
					diff_acc = fma(diff_term, vec3(vis), diff_acc);

				} else if (l_kind == 0u) {
					// ---- Punctual Light (Point / Spot, 0x00003cd8 - 0x00004304) ----
					vec3 to_l = l_pos - rel_pos;
					float d2 = fma(to_l.z, to_l.z, fma(to_l.y, to_l.y, to_l.x * to_l.x));
					float inv_d = rsq(d2);
					vec3 Ldir = to_l * inv_d;
					float x_r = l_invr2 * d2;
					float att_r = sat(fma(-x_r, x_r, 1.0));
					float inv_d2 = rcp(gmax(uintBitsToFloat(0x38d1b717u), l_rad2 + d2));
					float cos_t = fma(l_dir.z, Ldir.z, fma(l_dir.y, Ldir.y, l_dir.x * Ldir.x));
					float ndl = fma(Ldir.z, N_geom.z, fma(Ldir.y, N_geom.y, N_geom.x * Ldir.x));
					float spot = sat(fma(l_spot0, cos_t, l_spot1));
					float att = (spot * att_r) * (spot * att_r) * inv_d2;
					float irr = att * sat(gmax(0.0, ndl));

					vec3 p_diff = vec3(0.0);
					if (0.0 < irr && ((l_flags & 32u) != 0u)) {
						p_diff = (l_col * irr) * rough_diff_scale;
					}

					if (0.0 < att && ((l_flags & 256u) != 0u)) {
						uint sb = (l_shidx * 52u) + off3_dw;
						float vis = 1.0;
						if (0.0 < irr && ((l_flags & 16u) != 0u)) {
							uint ies_id = LD(3, sb + 17u) & 0xffffu;
							vis = eval_ies(Ldir, l_ax1, l_ax2, cos_t, ies_id);
						}
						uint sh_mode = bitfieldExtract(l_flags, 11, 2);
						if (sh_mode != 0u && 0.0 < irr) {
							float sh_fade = sat(fma(LDF(3, sb + 20u), cos_t, LDF(3, sb + 21u)));
							sh_fade = sh_fade * sh_fade;
							if (0.0 < sh_fade) {
								float su, sv, sz, face_f = 0.0;
								float z_w = 1.0;
								bool in_frustum = true;
								if (sh_mode != 2u) {
									float m00 = LDF(3, sb + 0u),  m01 = LDF(3, sb + 1u),  m02 = LDF(3, sb + 2u),  m03 = LDF(3, sb + 3u);
									float m10 = LDF(3, sb + 4u),  m11 = LDF(3, sb + 5u),  m12 = LDF(3, sb + 6u),  m13 = LDF(3, sb + 7u);
									float m20 = LDF(3, sb + 8u),  m21 = LDF(3, sb + 9u),  m22 = LDF(3, sb + 10u), m23 = LDF(3, sb + 11u);
									float m30 = LDF(3, sb + 12u), m31 = LDF(3, sb + 13u), m32 = LDF(3, sb + 14u), m33 = LDF(3, sb + 15u);
									z_w = fma(m30, rel_pos.x, fma(m31, rel_pos.y, fma(m32, rel_pos.z, m33)));
									float cz = fma(m20, rel_pos.x, fma(m21, rel_pos.y, fma(m22, rel_pos.z, m23)));
									float cy = fma(m10, rel_pos.x, fma(m11, rel_pos.y, fma(m12, rel_pos.z, m13)));
									float cx = fma(m00, rel_pos.x, fma(m01, rel_pos.y, fma(m02, rel_pos.z, m03)));
									float iw = rcp(z_w);
									su = iw * cx;
									sv = (-cy) * iw;
									sz = iw * cz;
									in_frustum = (1.0 >= gmax3(fma(-iw, cz, 1.0), abs(su), abs(sv)));
								} else {
									float ax = abs(to_l.x), ay = abs(to_l.y), az = abs(to_l.z);
									bool zd = (az >= ax) && (az >= ay);
									bool yd = (ay >= ax);
									face_f = zd ? (to_l.z < 0.0 ? 5.0 : 4.0)
									       : (yd ? (to_l.y < 0.0 ? 3.0 : 2.0)
									             : (to_l.x < 0.0 ? 1.0 : 0.0));
									float sc = zd ? (to_l.z < 0.0 ? -to_l.x : to_l.x)
									         : (yd ? to_l.x : (to_l.x < 0.0 ? to_l.z : -to_l.z));
									float tc = zd ? -to_l.y
									         : (yd ? (to_l.y < 0.0 ? -to_l.z : to_l.z) : -to_l.y);
									float ma = zd ? (to_l.z * 2.0) : (yd ? (to_l.y * 2.0) : (to_l.x * 2.0));
									float half_ma = 0.5 * abs(ma);
									float inv_hm = rcp(half_ma);
									sz = inv_hm * fma(-half_ma, LDF(3, sb + 10u), LDF(3, sb + 11u));
									su = (-sc) * inv_hm;
									sv = (-tc) * inv_hm;
								}
								if (local_bias_flag != 0.0) {
									float lb_off = (0.0 < ndl) ? -local_bias_val : local_bias_val;
									float bp0 = LDF(3, sb + 22u), bp1 = LDF(3, sb + 23u);
									sz = fma(bp0, rcp(fma(bp0, rcp(sz - bp1), lb_off)), bp1);
								}
								uint face_u = cvtu(face_f);
								float sc_u = LDF(3, sb + 50u);
								float sc_v = LDF(3, sb + 51u);
								uint tile_byte = l_shidx * 208u + (face_u << 4u) + 96u + off3_b;
								float tile_u = uintBitsToFloat(LD(3, BIDX(tile_byte, off3_b)));
								float tile_v = uintBitsToFloat(LD(3, BIDX(tile_byte + 4u, off3_b)));
								float au = fma(su, sc_u, tile_u);
								float av = fma(sc_v, sv, tile_v);
								float pcf_s = eval_pcf(3u, s0_base, au, av, sz, loc_ts, loc_inv_ts, loc_ksize, loc_koff, loc_kstr);
								float s_val = (in_frustum && (0.0 <= z_w)) ? sat(gmax(0.0, pcf_s)) : 1.0;
								float sh_str = LDF(3, sb + 19u);
								float s_adj = fma(sh_str, s_val - 1.0, 1.0) - 1.0;
								vis = fma(s_adj, vis * sh_fade, vis);
							}
						}

						// Optional light cookie (image_3[5])
						float cookie_mask = 1.0;
						if (bitfieldExtract(l_flags, 9, 2) > 0u) {
							float m00 = LDF(3, sb + 0u),  m01 = LDF(3, sb + 1u),  m02 = LDF(3, sb + 2u),  m03 = LDF(3, sb + 3u);
							float m10 = LDF(3, sb + 4u),  m11 = LDF(3, sb + 5u),  m12 = LDF(3, sb + 6u),  m13 = LDF(3, sb + 7u);
							float m20 = LDF(3, sb + 8u),  m21 = LDF(3, sb + 9u),  m22 = LDF(3, sb + 10u), m23 = LDF(3, sb + 11u);
							float m30 = LDF(3, sb + 12u), m31 = LDF(3, sb + 13u), m32 = LDF(3, sb + 14u), m33 = LDF(3, sb + 15u);
							float cx = fma(m02, rel_pos.z, fma(m01, rel_pos.y, fma(m00, rel_pos.x, m03)));
							float cy = fma(m12, rel_pos.z, fma(m11, rel_pos.y, fma(m10, rel_pos.x, m13)));
							float cz = fma(m22, rel_pos.z, fma(m21, rel_pos.y, fma(m20, rel_pos.x, m23)));
							float cw = fma(m32, rel_pos.z, fma(m31, rel_pos.y, fma(m30, rel_pos.x, m33)));
							cookie_mask = (gmax3(abs(cz), abs(cx), abs(cy)) > cw) ? 0.0 : 1.0;
							if ((l_flags & 128u) != 0u) {
								float iw = rcp(cw);
								float ck0 = LDF(3, sb + 28u), ck1 = LDF(3, sb + 29u);
								float ck2 = LDF(3, sb + 30u), ck3 = LDF(3, sb + 31u);
								float cu = fma(0.5, fma(ck2 * iw, cx, ck2), ck0);
								float cv = fma(ck3, fma(-0.5 * iw, cy, 0.5), ck1);
								vec3 ck_rgb = textureLod(sampler2D(image_3[5], samplers[4]), vec2(cu, cv), 0.0).xyz;
								p_diff *= ck_rgb;
							}
						}
						diff_acc = fma(vec3(cookie_mask * vis), p_diff * diff_w_sh, diff_acc);
					} else {
						diff_acc = fma(diff_w_un, p_diff, diff_acc);
					}
				}
			}
		}
	}

	// =========================================================================
	// Section 5 (0x00004314 - 0x000044ab): L2 Spherical Harmonics indirect diffuse
	// (9x BUFFER_LOAD_FORMAT_XYZ from buffers[4] indexed by flat in_param_7.x).
	// =========================================================================
	uint sh_base = floatBitsToUint(in_param_7.x);
	float sh_scale = SRTF(321u);
	float env_spec_scale = SRTF(322u); // s76
	float env_refl_scale = SRTF(323u); // s77
	float env_sh_en      = SRTF(324u); // s78
	float env_sh_clamp   = SRTF(325u); // s79
	float probe_mip_k    = SRTF(326u); // s10
	float global_mip_k   = SRTF(327u); // s11

	// Reflection vector R = reflect(-V, N_aniso)
	float neg2_ndv = -2.0 * NdotV_raw;
	vec3 R_vec = fma(-N_aniso, vec3(neg2_ndv), -V); // v68, v69, v70

	vec3 sh_c[9];
	for (uint i = 0u; i < 9u; ++i) {
		uint byte_a = ((sh_base + i) * 16u) + off4_b;
		uint dw_a = BIDX(byte_a, off4_b);
		sh_c[i] = vec3(LDF(4, dw_a), LDF(4, dw_a + 1u), LDF(4, dw_a + 2u));
	}

	float nx2_nz2 = fma(N_geom.z, -N_geom.z, N_geom.x * N_geom.x);
	vec3 sh_acc = sh_c[0] - sh_c[4];
	vec3 sh_c4_3 = fma(vec3(2.0), sh_c[4], sh_c[4]); // V_FMAC_F32 v22, 2.0, v22 -> 3*c4
	sh_acc = fma(vec3(nx2_nz2), sh_c[8], sh_acc);
	vec3 sh_y = fma(vec3(N_geom.y), sh_c4_3, sh_c[2]);
	sh_acc = fma(vec3(N_geom.z), sh_c[7] * N_geom.x, sh_acc);
	sh_y = fma(sh_c[5], vec3(N_geom.x), sh_y);
	sh_acc = fma(vec3(N_geom.x), sh_c[1], sh_acc);
	sh_acc = fma(vec3(N_geom.z), sh_c[3], sh_acc);
	sh_y = fma(sh_c[6], vec3(N_geom.z), sh_y);
	sh_acc = fma(sh_y, vec3(N_geom.y), sh_acc);
	vec3 sh_irrad = vec3(gmax(0.0, sh_scale * sh_acc.x),
	                     gmax(0.0, sh_scale * sh_acc.y),
	                     gmax(0.0, sh_scale * sh_acc.z)); // v9, v10, v8

	// =========================================================================
	// Section 6 (0x000044ac - 0x000050e7): Clustered Reflection Probes + Global Env
	// =========================================================================
	precise vec3 refl_acc = vec3(0.0); // v65, v66, v64
	float refl_rem = 1.0; // v67

	float one_m_r2 = 1.0 - rough_sq;
	float r_lerp_k = one_m_r2 * (rough_sq + fsqrt(sat(gmax(0.0, one_m_r2))));
	float ndv2 = sat(2.0 * NdotV);
	float mip_base = rough_sq * fma(rough, -ndv2, rough + ndv2);

	if (num_probes > 0u) {
		uint p_hdr = LD(0, BIDX((probe_cluster_off + cluster_idx) * 4u + off0_b, off0_b));
		uint lo_pr = p_hdr & 0xffffu;
		uint hi_pr = p_hdr >> 16u;

		float gi_luma = fma(sh_irrad.z, uintBitsToFloat(0x3e682fb4u),
		                fma(sh_irrad.y, uintBitsToFloat(0x400fca36u),
		                    uintBitsToFloat(0x3f2b0aadu) * sh_irrad.x));
		float r2_s = sat(gmax(0.0, rough_sq));
		float rough_smooth = (r2_s * r2_s) * fma(-2.0, r2_s, 3.0); // v13
		vec3 alb_sqrt = vec3(fsqrt(gmax(uintBitsToFloat(0x358637bdu), albedo.x)),
		                     fsqrt(gmax(uintBitsToFloat(0x358637bdu), albedo.y)),
		                     fsqrt(gmax(uintBitsToFloat(0x358637bdu), albedo.z)));
		vec3 R_dom = fma(vec3(r_lerp_k), R_vec - N_aniso, N_aniso); // v14, v15, v19

		uint max_pw = subgroupMax(alive ? hi_pr : 0u) >> 5u;
		uint min_pw = subgroupMin(alive ? lo_pr : 0xffffffffu) >> 5u;

		for (uint w = min_pw; w <= max_pw; ++w) {
			uint word_base = w << 5u;
			uint lane_mask = cluster_word_mask(word_base, lo_pr, hi_pr);
			uint bits = LD(1, BIDX((probe_word_off + cluster_word + w) * 4u + off1_b, off1_b)) & lane_mask;
			uint wave_mask = subgroupOr(alive ? bits : 0u);

			while (wave_mask != 0u && subgroupAny(refl_rem > 0.0)) {
				uint bit = uint(findLSB(wave_mask));
				wave_mask &= (wave_mask - 1u);
				if (refl_rem <= 0.0) continue;

				uint pr_idx = bit + word_base;
				uint pb = (pr_idx * 48u) + off5_dw; // 192 bytes = 48 dwords
				uint p_flags = LD(5, pb + 3u);
				uint p_t0 = bitfieldExtract(p_flags, 14, 2);
				uint p_t1 = bitfieldExtract(p_flags, 16, 2);
				uint p_type = (p_t0 == 1u && p_t1 == 1u) ? 2u : p_t0;

				vec4 row0 = vec4(LDF(5, pb + 4u),  LDF(5, pb + 5u),  LDF(5, pb + 6u),  LDF(5, pb + 7u));
				vec4 row1 = vec4(LDF(5, pb + 8u),  LDF(5, pb + 9u),  LDF(5, pb + 10u), LDF(5, pb + 11u));
				vec4 row2 = vec4(LDF(5, pb + 12u), LDF(5, pb + 13u), LDF(5, pb + 14u), LDF(5, pb + 15u));
				vec3 p_off = vec3(LDF(5, pb + 20u), LDF(5, pb + 21u), LDF(5, pb + 22u));
				bool parallax = ((p_flags & 1u) != 0u);
				uint cube_id = bitfieldExtract(p_flags, 4, 8);
				bool do_sh = (env_sh_en > 0.0) && ((p_flags & 4u) != 0u);
				bool sh_cl = ((p_flags & 8u) == 0u);

				if (p_type == 1u) {
					// Sphere reflection probe (0x000047c0)
					vec3 p_center = vec3(LDF(5, pb + 0u), LDF(5, pb + 1u), LDF(5, pb + 2u));
					float r_in = LDF(5, pb + 16u), r_inv_fade = LDF(5, pb + 17u), r_ext = LDF(5, pb + 18u);
					float r_tot = r_ext + r_in;
					float t_hit = 1.0;
					if (parallax) {
						vec3 d_p = rel_pos - p_center;
						float b_q = fma(d_p.z, R_dom.z, fma(R_dom.y, d_p.y, R_dom.x * d_p.x));
						float c_q = fma(r_tot, -r_tot, fma(d_p.z, d_p.z, fma(d_p.y, d_p.y, d_p.x * d_p.x)));
						float disc = gmax(0.0, fma(-4.0, c_q, (2.0 * b_q) * (2.0 * b_q)));
						t_hit = 0.5 * abs(fma(-2.0, b_q, fsqrt(disc)));
					}
					vec3 lp = vec3(
						fma(row0.x, rel_pos.x, fma(row0.y, rel_pos.y, fma(row0.z, rel_pos.z, row0.w - p_off.x))),
						fma(row1.x, rel_pos.x, fma(row1.y, rel_pos.y, fma(row1.z, rel_pos.z, row1.w - p_off.y))),
						fma(row2.x, rel_pos.x, fma(row2.y, rel_pos.y, fma(row2.z, rel_pos.z, row2.w - p_off.z)))
					);
					vec3 ld = vec3(
						fma(row0.x, R_dom.x, fma(row0.y, R_dom.y, row0.z * R_dom.z)),
						fma(row1.x, R_dom.x, fma(row1.y, R_dom.y, row1.z * R_dom.z)),
						fma(row2.x, R_dom.x, fma(row2.y, R_dom.y, row2.z * R_dom.z))
					);
					vec3 hit_v = fma(ld, vec3(t_hit), lp);
					float blend_k = parallax ? rough_smooth : 1.0;
					vec3 s_dir = fma(vec3(blend_k), ld - hit_v, hit_v);
					float hit_inv = rsq(fma(hit_v.z, hit_v.z, fma(hit_v.y, hit_v.y, hit_v.x * hit_v.x)));
					float d_ratio = t_hit * hit_inv;
					float lod = flog2(fma(probe_mip_k, fma(fma(-d_ratio, mip_base, mip_base), blend_k, d_ratio * mip_base), 1.0));
					vec3 cc = cube_coord(s_dir, float(cube_id));
					vec3 env_c = textureLod(sampler2DArray(image_4[3], samplers[6]), cc, lod).xyz;
					env_c = ((env_c * refl_rem) * env_refl_scale) * dfg_spec;
					if (do_sh) {
						vec3 sn = s_dir * rsq(fma(s_dir.z, s_dir.z, fma(s_dir.y, s_dir.y, s_dir.x * s_dir.x)));
						float sc = eval_sh_norm(sn, LDF(5, pb + 24u), LDF(5, pb + 25u), LDF(5, pb + 26u),
						                        LDF(5, pb + 27u), LDF(5, pb + 28u), LDF(5, pb + 29u),
						                        LDF(5, pb + 30u), LDF(5, pb + 31u), LDF(5, pb + 32u), gi_luma, sh_cl);
						env_c *= sc;
					}
					float env_m = textureLod(sampler2DArray(image_4[4], samplers[6]), cc, lod).x;
					vec3 dp = rel_pos - p_center;
					float dist = fsqrt(fma(dp.z, dp.z, fma(dp.y, dp.y, dp.x * dp.x)));
					float ft = sat(r_inv_fade * (r_tot - dist));
					float w_pr = (LDF(5, pb + 34u) * (ft * ft)) * fma(-2.0, ft, 3.0);
					refl_acc = fma(vec3(w_pr), env_c * alb_sqrt, refl_acc);
					refl_rem *= sat(fma(env_m * (-blend_k), w_pr, 1.0));
				} else if (p_type == 2u) {
					// Box reflection probe (0x00004b1c)
					vec3 lp = vec3(
						fma(row0.x, rel_pos.x, fma(row0.y, rel_pos.y, fma(row0.z, rel_pos.z, row0.w))),
						fma(row1.x, rel_pos.x, fma(row1.y, rel_pos.y, fma(row1.z, rel_pos.z, row1.w))),
						fma(row2.x, rel_pos.x, fma(row2.y, rel_pos.y, fma(row2.z, rel_pos.z, row2.w)))
					);
					vec3 ld = vec3(
						fma(row0.x, R_dom.x, fma(row0.y, R_dom.y, row0.z * R_dom.z)),
						fma(row1.x, R_dom.x, fma(row1.y, R_dom.y, row1.z * R_dom.z)),
						fma(row2.x, R_dom.x, fma(row2.y, R_dom.y, row2.z * R_dom.z))
					);
					float t_hit = 1.0;
					bool hit_ok = true;
					if (parallax) {
						vec3 ext = vec3(LDF(5, pb + 28u), LDF(5, pb + 29u), LDF(5, pb + 30u));
						float tx = rcp(ld.x) * (((0.0 < ld.x) ? ext.x : -ext.x) - lp.x);
						float ty = rcp(ld.y) * (((0.0 < ld.y) ? ext.y : -ext.y) - lp.y);
						float tz = rcp(ld.z) * (((0.0 < ld.z) ? ext.z : -ext.z) - lp.z);
						t_hit = gmin3(tz, tx, ty);
						hit_ok = (0.0 <= t_hit);
					}
					if (hit_ok) {
						vec3 hit_v = fma(ld, vec3(t_hit), lp - p_off);
						float blend_k = parallax ? rough_smooth : 1.0;
						vec3 s_dir = fma(vec3(blend_k), ld - hit_v, hit_v);
						float hit_inv = rsq(fma(hit_v.z, hit_v.z, fma(hit_v.y, hit_v.y, hit_v.x * hit_v.x)));
						float d_ratio = t_hit * hit_inv;
						float lod = flog2(fma(probe_mip_k, fma(fma(-d_ratio, mip_base, mip_base), blend_k, d_ratio * mip_base), 1.0));
						vec3 cc = cube_coord(s_dir, float(cube_id));
						vec3 env_c = textureLod(sampler2DArray(image_4[3], samplers[6]), cc, lod).xyz;
						env_c = ((env_c * refl_rem) * env_refl_scale) * dfg_spec;
						if (do_sh) {
							vec3 sn = s_dir * rsq(fma(s_dir.z, s_dir.z, fma(s_dir.y, s_dir.y, s_dir.x * s_dir.x)));
							float sc = eval_sh_norm(sn, LDF(5, pb + 32u), LDF(5, pb + 33u), LDF(5, pb + 34u),
							                        LDF(5, pb + 35u), LDF(5, pb + 36u), LDF(5, pb + 37u),
							                        LDF(5, pb + 38u), LDF(5, pb + 39u), LDF(5, pb + 40u), gi_luma, sh_cl);
							env_c *= sc;
						}
						float env_m = textureLod(sampler2DArray(image_4[4], samplers[6]), cc, lod).x;
						vec3 b_in = vec3(LDF(5, pb + 24u), LDF(5, pb + 25u), LDF(5, pb + 26u));
						float d2_b = 0.0;
						if (lp.y < -b_in.y) { float t = -b_in.y - lp.y; d2_b = t * t; }
						if (lp.x < -b_in.x) { float t = -b_in.x - lp.x; d2_b = fma(t, t, d2_b); }
						if (lp.z < -b_in.z) { float t = -b_in.z - lp.z; d2_b = fma(t, t, d2_b); }
						if (b_in.x < lp.x)  { float t = lp.x - b_in.x;  d2_b = fma(t, t, d2_b); }
						if (b_in.y < lp.y)  { float t = lp.y - b_in.y;  d2_b = fma(t, t, d2_b); }
						if (b_in.z < lp.z)  { float t = lp.z - b_in.z;  d2_b = fma(t, t, d2_b); }
						float ft = sat(fma(-LDF(5, pb + 23u), fsqrt(d2_b), 1.0));
						float w_pr = (LDF(5, pb + 27u) * (ft * ft)) * fma(-2.0, ft, 3.0);
						refl_acc = fma(vec3(w_pr), env_c * alb_sqrt, refl_acc);
						refl_rem *= sat(fma(env_m * (-blend_k), w_pr, 1.0));
					}
				}
			}
		}
	}

	// Global fallback cubemap (image_4[5], 0x00004f30 - 0x000050e7)
	vec3 R_glob = fma(vec3(r_lerp_k), R_vec - N_aniso, N_aniso);
	float glob_lod = flog2(fma(global_mip_k * rough_sq, fma(rough, -ndv2, rough + ndv2), 1.0));
	vec3 glob_cc = cube_coord(R_glob, 0.0);
	vec3 glob_c = textureLod(sampler2DArray(image_4[5], samplers[6]), glob_cc, glob_lod).xyz;
	glob_c = (glob_c * refl_rem) * dfg_spec;
	if (env_sh_en > 0.0) {
		float gi_luma = fma(sh_irrad.z, uintBitsToFloat(0x3e682fb4u),
		                fma(sh_irrad.y, uintBitsToFloat(0x400fca36u),
		                    uintBitsToFloat(0x3f2b0aadu) * sh_irrad.x));
		float sc = eval_sh_norm(R_glob, SRTF(328u), SRTF(329u), SRTF(330u), SRTF(331u),
		                        SRTF(332u), SRTF(333u), SRTF(334u), SRTF(335u), SRTF(336u),
		                        gi_luma, !(env_sh_clamp > 0.0));
		glob_c *= sc;
	}

	// =========================================================================
	// Section 7 (0x000050e8 - 0x00005530): Sun diffuse + cloud shadow,
	// pre-integrated fog/scatter (image_3[8]), vertex fog (in_param_1),
	// exposure, premultiplied alpha, V_CVT_PKRTZ_F16_F32 export.
	// =========================================================================
	if (has_sun) {
		float ndotl_sun = fma(sun_dir.z, N_geom.z, fma(sun_dir.y, N_geom.y, sun_dir.x * N_geom.x));
		vec3 sun_d = vec3(0.0);
		if (0.0 < ndotl_sun) {
			uint cloud_mode = SRTU(337u);
			float cloud_att = 1.0;
			if (cloud_mode == 1u) {
				float c0 = SRTF(338u), c1 = SRTF(339u), c2 = SRTF(340u), c3 = SRTF(341u), c4 = SRTF(342u), c5 = SRTF(343u);
				float px = -sun_dir.x * wpos.y;
				float pz = sun_dir.z * (-wpos.y);
				vec2 uv1 = vec2(fma(c2, fma(c3, px, rel_pos.x), c0),
				                fma(c2, fma(c3, pz, rel_pos.z), c1));
				float t1 = fexp2(c5 * flog2(sat(c4 + textureLod(sampler2D(image_3[6], samplers[7]), uv1, 0.0).x)));
				if (c4 < 1.0) {
					vec2 uv2 = vec2(fma(SRTF(346u), fma(SRTF(347u), px, rel_pos.x), SRTF(344u)),
					                fma(SRTF(346u), fma(SRTF(347u), pz, rel_pos.z), SRTF(345u)));
					float t2 = fexp2(SRTF(349u) * flog2(sat(SRTF(348u) + textureLod(sampler2D(image_3[7], samplers[7]), uv2, 0.0).x)));
					t1 *= t2;
				}
				float r_len = fsqrt(fma(rel_pos.z, rel_pos.z, fma(rel_pos.y, rel_pos.y, rel_pos.x * rel_pos.x)));
				float f_dist = gmax(sat(fma(SRTF(351u), r_len, SRTF(350u))),
				                    sat(fma(SRTF(353u), wpos.y, SRTF(352u))));
				float f2 = f_dist * f_dist;
				cloud_att = fma(f2, -t1, fma(f_dist, f_dist, t1));
			} else if (cloud_mode == 2u) {
				float sy = (abs(sun_dir.y) >= uintBitsToFloat(0x358637bdu)) ? sun_dir.y : uintBitsToFloat(0x358637bdu);
				float h_t = rcp(sy) * (SRTF(343u) - wpos.y);
				vec2 uv = vec2(SRTF(340u) * (SRTF(338u) + fma(sun_dir.x, h_t, wpos.x)),
				               SRTF(340u) * (SRTF(339u) + fma(sun_dir.z, h_t, wpos.z)));
				cloud_att = textureLod(sampler2D(image_3[6], samplers[7]), uv, 0.0).x;
			}
			float s_vis = (cloud_att * sun_shadow) * sat(gmax(0.0, ndotl_sun));
			float s_r = fma(uintBitsToFloat(0xbeaced5au), rough, 1.0);
			sun_d = (vec3(SRTF(354u), sun_col.y, sun_col.z) * s_r) * s_vis;
		}
		vec3 alb_s = vec3(
			sat(fma(uintBitsToFloat(0x3a030000u), albedo.x, uintBitsToFloat(0x3f7fe5cau))) - 1.0,
			sat(fma(uintBitsToFloat(0x3a030000u), albedo.y, uintBitsToFloat(0x3f7fe5cau))) - 1.0,
			sat(fma(uintBitsToFloat(0x3a030000u), albedo.z, uintBitsToFloat(0x3f7fe5cau))) - 1.0
		);
		diff_acc = fma(alb_s, sun_diff_k * sun_d, diff_acc + sun_d);
	}

	// Final lighting combine + screen-space scatter/fog (image_3[8])
	vec2 scr_uv = vec2(SRTF(232u) * gl_FragCoord.x, SRTF(233u) * gl_FragCoord.y);
	vec3 scr_fog = textureLod(sampler2D(image_3[8], samplers[6]), scr_uv, 0.0).xyz;

	vec3 alb_sqrt_f = vec3(fsqrt(gmax(uintBitsToFloat(0x358637bdu), albedo.x)),
	                       fsqrt(gmax(uintBitsToFloat(0x358637bdu), albedo.y)),
	                       fsqrt(gmax(uintBitsToFloat(0x358637bdu), albedo.z)));
	vec3 env_total = fma(alb_sqrt_f, env_refl_scale * glob_c, refl_acc);
	float spec_fres = fma(uintBitsToFloat(0x3d542e15u), rcp(dfg_r), uintBitsToFloat(0x3f72bd1fu));
	spec_acc = fma(vec3(spec_fres), env_total, spec_acc);

	vec3 alb_sat_d = vec3(
		sat(fma(uintBitsToFloat(0x3a030000u), albedo.x, uintBitsToFloat(0x3f7fe5cau))),
		sat(fma(uintBitsToFloat(0x3a030000u), albedo.y, uintBitsToFloat(0x3f7fe5cau))),
		sat(fma(uintBitsToFloat(0x3a030000u), albedo.z, uintBitsToFloat(0x3f7fe5cau)))
	);
	vec3 diff_final = fma(vec3(dfg_b), alb_sat_d * sh_irrad, uintBitsToFloat(0x3ea2f983u) * diff_acc);
	vec3 lit_rgb = fma(diff_final, albedo, env_spec_scale * spec_acc);

	float fog_t = 1.0 - in_param_1.w;
	vec3 fogged = fma(vec3(fog_t), lit_rgb, in_param_1.xyz);
	float exposure = SRTF(355u);
	vec3 exposed = fma(vec3(exposure), fogged, vec3(scr_fog.x, scr_fog.y, scr_fog.z));

	float final_a = in_param_2.w * sat(v34_alpha * v35_peel);
	vec3 premul = final_a * exposed;

	if (!alive) {
		discard;
		return;
	}

	uint pk_rg = (f32_to_f16_rtz(premul.y) << 16u) | f32_to_f16_rtz(premul.x);
	uint pk_ba = (f32_to_f16_rtz(final_a)  << 16u) | f32_to_f16_rtz(premul.z);
	out_mrt_0 = vec4(unpackHalf2x16(pk_rg), unpackHalf2x16(pk_ba));
}
