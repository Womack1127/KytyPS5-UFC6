// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/shader/recompiler/backend/spirv/spirvCoordFix.h"

#include <algorithm>
#include <map>
#include <unordered_map>

namespace Libs::Graphics::ShaderRecompiler::Spirv {

namespace {

constexpr uint32_t kMagic = 0x07230203u;

enum Op : uint32_t {
	OpTypeInt            = 21,
	OpTypeVector         = 23,
	OpConstant           = 43,
	OpFunction           = 54,
	OpCompositeConstruct = 80,
	OpImageFetch         = 95,
	OpImageRead          = 98,
	OpImageWrite         = 99,
	OpBitcast            = 124,
	OpShiftRightLogical  = 194,
	OpShiftLeftLogical   = 196,
	OpBitwiseOr          = 197,
	OpBitwiseAnd         = 199,
	OpBitFieldUExtract   = 203,
};

struct Module {
	const std::vector<uint32_t>& w;
	std::unordered_map<uint32_t, bool>                          int32_types; // id -> signed
	std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> vec_types;   // id -> component type, count
	std::unordered_map<uint32_t, size_t>                        type_at;     // id -> word behind its declaration
	std::unordered_map<uint32_t, uint32_t>                      constants;   // 32-bit integer constants
	std::unordered_map<uint32_t, size_t>                        defs;        // result id -> word of the instruction
	size_t                                                      functions = 0;

	[[nodiscard]] uint32_t Opcode(size_t at) const { return w[at] & 0xffffu; }
	[[nodiscard]] uint32_t Count(size_t at) const { return w[at] >> 16u; }

	// The instruction that makes `id`, when it is `op` with two operands; 0 otherwise.
	[[nodiscard]] size_t Binary(uint32_t id, uint32_t op) const {
		const auto it = defs.find(id);
		return it != defs.end() && Opcode(it->second) == op && Count(it->second) == 5u ? it->second : 0;
	}
	[[nodiscard]] bool Is(uint32_t id, uint32_t value) const {
		const auto it = constants.find(id);
		return it != constants.end() && it->second == value;
	}
	// `id` is  other & 0xffff : gives other.
	[[nodiscard]] uint32_t Low16Of(uint32_t id) const {
		const size_t at = Binary(id, OpBitwiseAnd);
		if (at == 0) return 0;
		if (Is(w[at + 4u], 0xffffu)) return w[at + 3u];
		if (Is(w[at + 3u], 0xffffu)) return w[at + 4u];
		return 0;
	}
	// `id` cannot be above 0xffff: a 16-bit field from bit 0, or  something & 0xffff .
	[[nodiscard]] bool Fits16(uint32_t id) const {
		if (Low16Of(id) != 0) return true;
		const auto it = defs.find(id);
		return it != defs.end() && Opcode(it->second) == OpBitFieldUExtract && Count(it->second) == 6u &&
		       Is(w[it->second + 4u], 0u) && Is(w[it->second + 5u], 16u);
	}
	[[nodiscard]] uint32_t TypeOf(uint32_t id) const {
		const auto it = defs.find(id);
		return it != defs.end() ? w[it->second + 1u] : 0;
	}
};

struct Site {
	size_t   at;       // the old coordinate's instruction
	uint32_t vec_type; // its type (two 32-bit integers)
	uint32_t x, y;
};

// coordinate = (pack & 0xffff, (pack >> 16) & 0xffff) with pack = x | (y << 16), x and y 16 bits wide.
bool Match(const Module& m, uint32_t coord, Site& site) {
	const auto it = m.defs.find(coord);
	if (it == m.defs.end() || m.Opcode(it->second) != OpCompositeConstruct || m.Count(it->second) != 5u) return false;
	const size_t at  = it->second;
	const auto   vec = m.vec_types.find(m.w[at + 1u]);
	if (vec == m.vec_types.end() || vec->second.second != 2u || !m.int32_types.contains(vec->second.first)) return false;
	const uint32_t pack = m.Low16Of(m.w[at + 3u]);
	const uint32_t high = m.Low16Of(m.w[at + 4u]);
	if (pack == 0 || high == 0) return false;
	const size_t shr = m.Binary(high, OpShiftRightLogical);
	if (shr == 0 || m.w[shr + 3u] != pack || !m.Is(m.w[shr + 4u], 16u)) return false;
	const size_t join = m.Binary(pack, OpBitwiseOr);
	if (join == 0) return false;
	for (int swap = 0; swap < 2; swap++) {
		const uint32_t x   = m.w[join + (swap != 0 ? 4u : 3u)];
		const size_t   shl = m.Binary(m.w[join + (swap != 0 ? 3u : 4u)], OpShiftLeftLogical);
		if (shl == 0 || !m.Is(m.w[shl + 4u], 16u)) continue;
		const uint32_t y = m.w[shl + 3u];
		if (!m.Fits16(x) || !m.Fits16(y)) continue;
		if (m.TypeOf(x) != vec->second.first || m.TypeOf(y) != vec->second.first) continue;
		site = {at, m.w[at + 1u], x, y};
		return true;
	}
	return false;
}

} // namespace

uint32_t UnpackPackedImageCoords(std::vector<uint32_t>& spirv) {
	if (spirv.size() < 5u || spirv[0] != kMagic) return 0;
	Module m {.w = spirv, .int32_types = {}, .vec_types = {}, .type_at = {}, .constants = {}, .defs = {}};
	std::vector<std::pair<size_t, size_t>> image_uses; // instruction, word of its coordinate
	for (size_t at = 5; at < spirv.size();) {
		const uint32_t count = m.Count(at);
		const uint32_t op    = m.Opcode(at);
		if (count == 0u || at + count > spirv.size()) return 0; // not a module this code understands
		if (m.functions == 0) {
			if (op == OpFunction) {
				m.functions = at;
			} else if (op == OpTypeInt && count == 4u && spirv[at + 2u] == 32u) {
				m.int32_types[spirv[at + 1u]] = spirv[at + 3u] != 0u;
				m.type_at[spirv[at + 1u]]     = at + count;
			} else if (op == OpTypeVector && count == 4u) {
				m.vec_types[spirv[at + 1u]] = {spirv[at + 2u], spirv[at + 3u]};
				m.type_at[spirv[at + 1u]]   = at + count;
			} else if (op == OpConstant && count == 4u && m.int32_types.contains(spirv[at + 1u])) {
				m.constants[spirv[at + 2u]] = spirv[at + 3u];
			}
		} else {
			switch (op) {
				case OpCompositeConstruct:
				case OpShiftRightLogical:
				case OpShiftLeftLogical:
				case OpBitwiseOr:
				case OpBitwiseAnd:
				case OpBitFieldUExtract:
					if (count >= 3u) m.defs[spirv[at + 2u]] = at;
					break;
				case OpImageFetch:
				case OpImageRead:
					if (count >= 5u) image_uses.emplace_back(at, at + 4u);
					break;
				case OpImageWrite:
					if (count >= 4u) image_uses.emplace_back(at, at + 2u);
					break;
				default: break;
			}
		}
		at += count;
	}
	if (m.functions == 0 || image_uses.empty()) return 0;

	std::map<size_t, Site>             sites; // by position of the old coordinate
	std::vector<std::pair<size_t, size_t>> patched; // word of a coordinate operand, position of its site
	for (const auto& [instruction, word]: image_uses) {
		Site site {};
		if (Match(m, spirv[word], site)) {
			sites.emplace(site.at, site);
			patched.emplace_back(word, site.at);
		}
	}
	if (sites.empty()) return 0;

	// The signed pair type: the module's own, or a new one (and a signed 32-bit integer when there is none).
	uint32_t       bound       = spirv[3];
	uint32_t       signed_int  = 0;
	size_t         signed_at   = 0;
	for (const auto& [id, is_signed]: m.int32_types) {
		if (is_signed && (signed_int == 0 || m.type_at[id] < signed_at)) {
			signed_int = id;
			signed_at  = m.type_at[id];
		}
	}
	uint32_t signed_pair = 0;
	for (const auto& [id, vec]: m.vec_types) {
		if (signed_int != 0 && vec.first == signed_int && vec.second == 2u) signed_pair = id;
	}
	std::vector<uint32_t> new_types;
	size_t                types_at = 0;
	if (signed_pair == 0) {
		// Right behind the unsigned pair type when the signed integer is already known there; else before the functions.
		const size_t behind_pair = m.type_at[sites.begin()->second.vec_type];
		types_at                 = signed_int != 0 && signed_at <= behind_pair ? behind_pair : m.functions;
		if (signed_int == 0) {
			signed_int = bound++;
			new_types.insert(new_types.end(), {(4u << 16u) | OpTypeInt, signed_int, 32u, 1u});
		}
		signed_pair = bound++;
		new_types.insert(new_types.end(), {(4u << 16u) | OpTypeVector, signed_pair, signed_int, 2u});
	}

	// New coordinate per site; the old one goes when nothing else in the module names it.
	std::unordered_map<size_t, uint32_t> new_coord;
	std::unordered_map<size_t, bool>     drop_old;
	for (const auto& [at, site]: sites) {
		const uint32_t old_id = spirv[at + 2u];
		size_t         named  = 0;
		for (size_t word = 5; word < spirv.size(); word++) {
			if (spirv[word] == old_id) named++;
		}
		size_t ours = 1; // its own result word
		for (const auto& [word, site_at]: patched) {
			if (site_at == at) ours++;
		}
		drop_old[at]  = named == ours;
		new_coord[at] = bound + 1u; // bound: the unsigned pair, bound + 1: the same as a signed pair
		bound += 2u;
	}
	for (const auto& [word, site_at]: patched) {
		spirv[word] = new_coord[site_at];
	}

	std::vector<uint32_t> out;
	out.reserve(spirv.size() + new_types.size() + sites.size() * 9u);
	size_t copied = 0;
	auto   copy_to = [&](size_t end) {
		out.insert(out.end(), spirv.begin() + static_cast<std::ptrdiff_t>(copied), spirv.begin() + static_cast<std::ptrdiff_t>(end));
		copied = end;
	};
	if (!new_types.empty()) {
		copy_to(types_at);
		out.insert(out.end(), new_types.begin(), new_types.end());
	}
	for (const auto& [at, site]: sites) {
		const size_t   end   = at + m.Count(at);
		const uint32_t plain = new_coord[at] - 1u;
		copy_to(drop_old[at] ? at : end);
		copied = end;
		out.insert(out.end(), {(5u << 16u) | OpCompositeConstruct, site.vec_type, plain, site.x, site.y,
		                       (4u << 16u) | OpBitcast, signed_pair, new_coord[at], plain});
	}
	copy_to(spirv.size());
	out[3] = bound;
	spirv  = std::move(out);
	return static_cast<uint32_t>(patched.size());
}

} // namespace Libs::Graphics::ShaderRecompiler::Spirv
