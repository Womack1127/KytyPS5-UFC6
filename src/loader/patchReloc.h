// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_INCLUDE_EMULATOR_LOADER_PATCHRELOC_H_
#define EMULATOR_INCLUDE_EMULATOR_LOADER_PATCHRELOC_H_

// Cheat edits on another game version: an edit whose old bytes were found at another place moves
// there, and its new instructions' relative operands (call/jmp/jcc rel8/rel32, [rip+disp]) are
// checked with a real decoder. A target inside another edit (Pace v3's hooks and code caves) is
// corrected by the difference of the two edits' shifts; a near target (same function, which moved
// whole) stays; a far one (a data constant, another function) blocks the move.
// Header-only so lab/tester-patch/reloctest.cpp runs the same code on a real eboot.

#include <Zydis/Zydis.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace Loader::GamePatch::Reloc {

constexpr int64_t NearBytes = 0x10000; // a relative target this close is taken as the same function

inline ZydisDecoder& Decoder() {
	static ZydisDecoder decoder = [] {
		ZydisDecoder value {};
		ZydisDecoderInit(&value, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
		return value;
	}();
	return decoder;
}

// Instruction starts in buf[0..size) found by decoding from `start`.
inline std::vector<size_t> Starts(const uint8_t* buf, size_t size, size_t start) {
	std::vector<size_t>     out;
	ZydisDecodedInstruction inst;
	for (size_t at = start; at < size;) {
		if (!ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&Decoder(), nullptr, buf + at, size - at, &inst))) {
			break;
		}
		out.push_back(at);
		at += inst.length;
	}
	return out;
}

// `code` holds the new version's bytes [code_rva, code_rva + code_size) around the edit, which was
// found at rva_new (cheat file: rva_old). `delta_at(rva_old)` gives the shift of the edit that covers
// an old address, if any. On success the relative operands of `on` are rewritten in place.
inline bool Fix(std::vector<uint8_t>& on, const std::vector<uint8_t>& off, uint64_t rva_old, uint64_t rva_new,
                const uint8_t* code, uint64_t code_rva, size_t code_size,
                const std::function<std::optional<int64_t>(uint64_t)>& delta_at, std::string* why) {
	size_t first = on.size();
	size_t last  = 0;
	for (size_t i = 0; i < on.size(); i++) {
		if (on[i] != off[i]) {
			first = std::min(first, i);
			last  = i;
		}
	}
	if (first == on.size()) {
		return true;
	}
	// Context: up to 64 bytes of the new version before the edit (to find instruction starts) and 16 after.
	const uint64_t at       = rva_new - code_rva;
	const size_t   before   = static_cast<size_t>(std::min<uint64_t>(64, at));
	const size_t   after    = static_cast<size_t>(std::min<uint64_t>(16, code_size - at - on.size()));
	const size_t   ws       = before; // edit start in the buffers
	std::vector<uint8_t> old_buf(code + at - before, code + at + on.size() + after);
	std::vector<uint8_t> new_buf = old_buf;
	std::memcpy(new_buf.data() + ws, on.data(), on.size());

	// The instruction start at or before the first changed byte that most decode starts agree on.
	std::vector<std::pair<size_t, int>> votes;
	for (size_t s = 0; s < std::min<size_t>(16, ws + 1); s++) {
		const auto starts = Starts(old_buf.data(), old_buf.size(), s);
		size_t     best   = SIZE_MAX;
		for (const auto b: starts) {
			if (b <= ws + first) {
				best = b;
			}
		}
		// Only a start that decodes on through the changed bytes votes (one that breaks off earlier was
		// in data or out of step).
		if (best == SIZE_MAX || starts.back() <= ws + last) {
			continue;
		}
		auto it = std::find_if(votes.begin(), votes.end(), [&](const auto& v) { return v.first == best; });
		if (it != votes.end()) {
			it->second++;
		} else {
			votes.emplace_back(best, 1);
		}
	}
	if (votes.empty()) {
		*why = "no instruction start before the edit";
		return false;
	}
	const size_t sync = std::max_element(votes.begin(), votes.end(), [](const auto& a, const auto& b) {
		                    return a.second != b.second ? a.second < b.second : a.first < b.first;
	                    })->first;

	const int64_t d_self = static_cast<int64_t>(rva_new) - static_cast<int64_t>(rva_old);
	for (size_t p = sync; p <= ws + last;) {
		ZydisDecodedInstruction inst;
		ZydisDecodedOperand     ops[ZYDIS_MAX_OPERAND_COUNT];
		const ZyanStatus status = ZydisDecoderDecodeFull(&Decoder(), new_buf.data() + p, new_buf.size() - p, &inst, ops);
		if (!ZYAN_SUCCESS(status)) {
			char hex[64] = {};
			for (size_t i = 0; i < 8 && p + i < new_buf.size(); i++) {
				std::snprintf(hex + i * 3, 4, " %02x", new_buf[p + i]);
			}
			*why = "new bytes do not decode at +" + std::to_string(static_cast<int64_t>(p) - static_cast<int64_t>(ws)) +
			       " (status " + std::to_string(status) + "," + hex + ")";
			return false;
		}
		const size_t len = inst.length;
		const bool   same = std::memcmp(new_buf.data() + p, old_buf.data() + p, len) == 0;
		// Relative fields: branch immediates and [rip+disp].
		struct Field {
			size_t  offset;
			size_t  bytes;
			int64_t value;
		};
		std::vector<Field> fields;
		for (int i = 0; i < 2; i++) {
			if (inst.raw.imm[i].is_relative) {
				fields.push_back({inst.raw.imm[i].offset, inst.raw.imm[i].size / 8u, inst.raw.imm[i].value.s});
			}
		}
		for (uint8_t i = 0; i < inst.operand_count_visible; i++) {
			if (ops[i].type == ZYDIS_OPERAND_TYPE_MEMORY && ops[i].mem.base == ZYDIS_REGISTER_RIP) {
				fields.push_back({inst.raw.disp.offset, inst.raw.disp.size / 8u, inst.raw.disp.value});
			}
		}
		for (const auto& f: fields) {
			if (same) {
				break; // unchanged instruction: the new version's own bytes, already right there
			}
			const int64_t ip_old    = static_cast<int64_t>(rva_old) + static_cast<int64_t>(p) - static_cast<int64_t>(ws);
			const int64_t target    = ip_old + static_cast<int64_t>(len) + f.value;
			const auto    d_target  = delta_at(static_cast<uint64_t>(target));
			int64_t       value     = f.value;
			if (d_target.has_value()) {
				value += *d_target - d_self;
			} else if (std::llabs(target - ip_old) > NearBytes) {
				*why = "far reference at +" + std::to_string(static_cast<int64_t>(p) - static_cast<int64_t>(ws));
				return false;
			}
			if (value == f.value) {
				continue;
			}
			const int64_t lim = f.bytes >= 8 ? INT64_MAX : (int64_t {1} << (f.bytes * 8 - 1)) - 1;
			const size_t  pos = p + f.offset;
			if (value > lim || value < -lim - 1 || pos < ws || pos + f.bytes > ws + on.size()) {
				*why = "relative field cannot be rewritten at +" + std::to_string(static_cast<int64_t>(pos) - static_cast<int64_t>(ws));
				return false;
			}
			for (size_t b = 0; b < f.bytes; b++) {
				on[pos - ws + b] = static_cast<uint8_t>(static_cast<uint64_t>(value) >> (8 * b));
			}
		}
		p += len;
	}
	return true;
}

} // namespace Loader::GamePatch::Reloc

#endif /* EMULATOR_INCLUDE_EMULATOR_LOADER_PATCHRELOC_H_ */
