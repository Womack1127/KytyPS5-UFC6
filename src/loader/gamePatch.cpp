// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "loader/gamePatch.h"

#include "common/assert.h"
#include "common/baseUpscaler.h"
#include "common/emulatorConfig.h"
#include "common/file.h"
#include "common/stringUtils.h"
#include "common/virtualMemory.h"
#include "common/switches.h"
#include "kernel/memory.h"
#include "loader/elf.h"
#include "loader/modLog.h"
#include "loader/modLogStub.h"
#include "loader/patchReloc.h"
#include "loader/runtimeLinker.h"
#include "loader/systemContent.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <optional>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>
#include <xbyak/xbyak.h>
#include <xbyak/xbyak_util.h>

namespace Loader::GamePatch {

namespace {

constexpr uint64_t kPageSize = 0x4000;

struct Write {
	uint64_t             source_address = 0;
	uint64_t             target_address = 0;
	std::vector<uint8_t> off;
	std::vector<uint8_t> on;
	std::string          mod; // the mod this write belongs to, for the mismatch log
	// "optional": true: the feature works without this edit, so on another game version it is left out
	// when it is not found, instead of taking the feature with it.
	bool optional = false;
	// "float": x: the edit's [rip+disp32] points at a read-only float of about this value. It moves on
	// its own between game versions, so it is checked, and looked up there (PointAtFloat). 0: none.
	float constant = 0.0f;
};

struct Plan {
	std::string              title_id;
	std::string              version;
	std::string              process;
	std::vector<Write>       writes;
	std::vector<std::string> mod_names;
	std::vector<uint64_t>    cave_pages;
	// Read-only logging hooks from the mods' "log" arrays (see modLog.h). Their bytes are checked
	// like writes: writes[i] belongs to log_hooks[i].
	std::vector<ModLog::Hook> log_hooks;
	std::string               log_file;
};

using Json = nlohmann::json;

std::unique_ptr<Plan> g_pending_plan;
// Where a cheat file put UFC 6's PSSR quality-mode patch (make_pro_patch.py: mov ecx, 0x900 + q;
// jmp +2; jmp -9), or 0.
std::atomic<uint64_t> g_pssr_quality_site {0};

bool IsPssrQualityPatch(const std::vector<uint8_t>& on) {
	return on.size() == 9 && on[0] == 0xb9 && on[2] == 0x09 && on[3] == 0x00 && on[4] == 0x00 &&
	       on[5] == 0xeb && on[6] == 0x02 && on[7] == 0xeb && on[8] == 0xf7;
}
std::vector<uint64_t> g_applied_cave_pages;

bool Fail(std::string* error, std::string message) {
	*error = std::move(message);
	return false;
}

bool ParseBytes(const std::string& text, std::vector<uint8_t>* bytes) {
	if (text.empty() || (text.size() % 2) != 0) {
		return false;
	}

	bytes->resize(text.size() / 2);
	for (size_t index = 0; index < bytes->size(); index++) {
		(*bytes)[index] = static_cast<uint8_t>(std::stoul(text.substr(index * 2, 2), nullptr, 16));
	}
	return true;
}

bool LoadPlan(const std::filesystem::path& path, Plan* plan, std::string* error) {
	std::ifstream file(path, std::ios::binary);
	if (!file) {
		return Fail(error, "could not read cheat file");
	}

	const auto root = Json::parse(file, nullptr, false);
	if (!root.is_object() || !root.contains("id") || !root.contains("version") ||
	    !root.contains("process") || !root.contains("mods")) {
		return Fail(error, "expected a GoldHEN-style mods JSON file");
	}
	plan->title_id = root["id"].get<std::string>();
	plan->version  = root["version"].get<std::string>();
	plan->process  = root["process"].get<std::string>();

	std::vector<Write> hook_checks;
	for (const auto& mod: root["mods"]) {
		if (!mod.value("enabled", true)) {
			continue;
		}
		const auto name = mod["name"].get<std::string>();
		plan->mod_names.push_back(name);
		if (mod.contains("log")) {
			plan->log_file = mod.value("log_file", plan->log_file);
			for (const auto& entry: mod["log"]) {
				ModLog::Hook hook;
				hook.name           = entry.value("name", std::string("?"));
				hook.source_address = std::stoull(entry["offset"].get<std::string>(), nullptr, 16);
				hook.mode           = entry.value("mode", std::string());
				hook.args           = entry.value("args", std::string());
				hook.ret            = entry.value("ret", false);
				const auto& mode    = hook.mode;
				if (!ParseBytes(entry["off"].get<std::string>(), &hook.moved) ||
				    hook.moved.size() < 5 || hook.args.size() > 6 ||
				    hook.args.find_first_not_of("iqpsSt") != std::string::npos ||
				    !(mode.empty() || mode == "once" || mode == "resp_open" ||
				      mode == "resp_set" || mode == "resp_send")) {
					return Fail(error, "invalid log hook " + hook.name);
				}
				Write check;
				check.source_address = hook.source_address;
				check.off            = hook.moved;
				check.on             = hook.moved;
				check.mod            = name + " (log hook)";
				hook_checks.push_back(std::move(check));
				plan->log_hooks.push_back(std::move(hook));
			}
		}
		if (!mod.contains("memory")) {
			continue;
		}
		for (const auto& entry: mod["memory"]) {
			Write write;
			write.source_address = std::stoull(entry["offset"].get<std::string>(), nullptr, 16);
			if (!ParseBytes(entry["off"].get<std::string>(), &write.off) ||
			    !ParseBytes(entry["on"].get<std::string>(), &write.on) ||
			    write.off.size() != write.on.size()) {
				return Fail(error, "invalid mod memory bytes");
			}
			write.optional = entry.value("optional", false);
			write.constant = entry.value("float", 0.0f);
			write.mod      = name;
			plan->writes.push_back(std::move(write));
		}
	}
	if (!plan->log_hooks.empty() && plan->log_file.empty()) {
		return Fail(error, "a mod with a log array needs a log_file");
	}
	// Ahead of the real writes, so a cheat that patches the same bytes wins (the hook is then skipped).
	plan->writes.insert(plan->writes.begin(), hook_checks.begin(), hook_checks.end());
	return true;
}

bool ValidateGame(const Plan& plan, const Program* main_program, std::string* error) {
	if (main_program == nullptr || main_program->base_vaddr == 0) {
		return Fail(error, "main executable is not loaded");
	}
	std::string title_id;
	std::string version;
	if (!SystemContentParamSfoGetString("TITLE_ID", &title_id) || title_id.empty()) {
		// A game dump without sce_sys/param.sfo (or param.json) has no title: not fatal (GitHub #13 stopped
		// here). Every edit is still byte-checked against this eboot, so a different game gets none.
		::printf("Game cheat: the game's title is unknown (sce_sys/param.sfo or param.json missing?), checking "
		         "the %s cheat by its bytes only\n",
		         plan.title_id.c_str());
	} else if (!Common::EqualNoCase(title_id, plan.title_id)) {
		return Fail(error, "cheat file is for " + plan.title_id + ", the game is " + title_id);
	}
	// Another version or exe name: not fatal. ApplyPending byte-checks every edit and drops the
	// features whose bytes differ, so only edits that fit this copy of the game are applied.
	SystemContentParamSfoGetString("APP_VER", &version);
	const auto process = main_program->file_name.filename().string();
	if (version != plan.version || !Common::EqualNoCase(process, plan.process)) {
		::printf("Game cheat: made for %s %s, this game is %s %s; applying only the edits whose "
		         "bytes match\n",
		         plan.version.c_str(), plan.process.c_str(), version.c_str(), process.c_str());
	}
	return true;
}

void Translate(const Program& program, uint64_t source_base, uint64_t source_address,
               uint64_t* target_address) {
	if (source_address >= source_base) {
		*target_address = program.base_vaddr + source_address - source_base;
		return;
	}
	*target_address = program.base_vaddr - (source_base - source_address);
}

bool IsInsideProgram(const Program& program, uint64_t address, size_t size) {
	return size != 0 && address >= program.base_vaddr &&
	       address + size <= program.base_vaddr + program.mapped_size;
}

bool IsZero(const std::vector<uint8_t>& bytes) {
	return std::all_of(bytes.begin(), bytes.end(), [](uint8_t byte) { return byte == 0; });
}

bool TranslateAndValidate(Plan* plan, const Program& program, uint64_t source_base) {
	for (auto& write: plan->writes) {
		Translate(program, source_base, write.source_address, &write.target_address);
		if (!IsZero(write.off) &&
		    (!IsInsideProgram(program, write.target_address, write.off.size()) ||
		     std::memcmp(reinterpret_cast<const void*>(write.target_address), write.off.data(),
		                 write.off.size()) != 0)) {
			return false;
		}
	}
	return true;
}

// The process module did not match: name the mods whose bytes differ, assuming the cheat file's
// offsets are relative to the module base (source base 0, as for UFC 6's eboot.bin).
void LogMismatch(const Plan& plan, const Program& program) {
	auto hex = [](const uint8_t* bytes, size_t size) {
		std::string out;
		char        buf[3];
		for (size_t i = 0; i < size && i < 16; i++) {
			std::snprintf(buf, sizeof(buf), "%02X", bytes[i]);
			out += buf;
		}
		return out;
	};
	int bad = 0;
	for (const auto& write: plan.writes) {
		if (IsZero(write.off)) {
			continue;
		}
		const uint64_t address = program.base_vaddr + write.source_address;
		const bool     inside  = IsInsideProgram(program, address, write.off.size());
		if (inside && (std::memcmp(reinterpret_cast<const void*>(address), write.off.data(),
		                           write.off.size()) == 0 ||
		               std::memcmp(reinterpret_cast<const void*>(address), write.on.data(),
		                           write.on.size()) == 0)) {
			continue;
		}
		if (++bad <= 12) {
			::printf("Game cheat mismatch: %s at 0x%llx expected %s found %s\n", write.mod.c_str(),
			         static_cast<unsigned long long>(write.source_address),
			         hex(write.off.data(), write.off.size()).c_str(),
			         inside ? hex(reinterpret_cast<const uint8_t*>(address), write.off.size()).c_str()
			                : "outside the module");
		}
	}
	::printf("Game cheat mismatch: %d of %zu byte checks differ in %s\n", bad, plan.writes.size(),
	         program.file_name.filename().string().c_str());
}

// Modified dumps (a patched or backported eboot.bin): keep source base 0 and drop every feature
// (mods with the same name before ':' or before a trailing number, e.g. "No crowd 1".."4") that has
// a byte check that differs, so a feature is applied whole or not at all. Bytes that already equal
// "on" (patched on disk) count as matching. A differing log hook keeps the old all-or-nothing.
// ponytail: features are independent only by name; a cross-feature dependency would need a table.
std::string FeatureOf(std::string name) {
	// The crowd removal without its animation patch crashed loading a fight (01.004: crowd 1-4 found,
	// the animation edit not), so the two go together.
	if (name == "No crowd animation") {
		return "No crowd";
	}
	if (const auto colon = name.find(':'); colon != std::string::npos) {
		return name.substr(0, colon);
	}
	while (!name.empty() && ((name.back() >= '0' && name.back() <= '9') || name.back() == ' ')) {
		name.pop_back();
	}
	return name;
}

// The edit's byte check with the displacements that move between game versions by other amounts
// than the edit left open (-1): the 4 bytes of every call/jmp rel32 and jcc rel32 (also the part of
// one cut off by the edit's end, Pace v3 hooks 1) and of every [rip+disp32] (decoded; the data it
// reads moves on its own, "Fight at the PS5 pace", Pace v3 hooks 2). Empty when there is none, when
// the edit changes such bytes or when fewer than 16 fixed bytes remain.
std::vector<int> MaskRelative(const std::vector<uint8_t>& off, const std::vector<uint8_t>& on) {
	std::vector<int> pattern(off.begin(), off.end());
	size_t           open = 0;
	auto             unchanged = [&](size_t from, size_t to) {
		return std::equal(off.begin() + from, off.begin() + to, on.begin() + from);
	};
	auto mask = [&](size_t from, size_t to) {
		for (size_t k = from; k < to; k++) {
			open += pattern[k] >= 0 ? 1 : 0;
			pattern[k] = -1;
		}
	};
	for (size_t i = 0; i < off.size(); i++) {
		size_t disp = 0;
		if (off[i] == 0xE8 || off[i] == 0xE9) {
			disp = i + 1;
		} else if (off[i] == 0x0F && i + 1 < off.size() && (off[i + 1] & 0xF0u) == 0x80u) {
			disp = i + 2;
		}
		if (disp == 0 || disp >= off.size()) {
			continue;
		}
		const size_t end = std::min(disp + 4, off.size());
		if (!unchanged(disp, end)) {
			if (end == disp + 4) {
				return {};
			}
			continue; // cut off and rewritten: a stray 0xE8 in the last bytes, keep them checked
		}
		mask(disp, end);
	}
	// [rip+disp32], decoded from the first start whose instructions run on to the edit's last 15 bytes.
	// Zeros after the edit let the instruction it cuts off decode as well (the controller reading edit
	// ends 2 bytes into such a displacement).
	std::vector<uint8_t> padded(off);
	padded.resize(off.size() + 15, 0);
	for (size_t s = 0; s < std::min<size_t>(16, off.size()); s++) {
		const auto starts = Reloc::Starts(off.data(), off.size(), s);
		if (starts.empty() || starts.back() + 15 < off.size()) {
			continue;
		}
		for (size_t at = starts.front(); at < off.size();) {
			ZydisDecodedInstruction inst;
			ZydisDecodedOperand     ops[ZYDIS_MAX_OPERAND_COUNT];
			if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&Reloc::Decoder(), padded.data() + at, padded.size() - at, &inst, ops))) {
				break;
			}
			for (uint8_t k = 0; k < inst.operand_count_visible; k++) {
				if (ops[k].type != ZYDIS_OPERAND_TYPE_MEMORY || ops[k].mem.base != ZYDIS_REGISTER_RIP ||
				    inst.raw.disp.size != 32) {
					continue;
				}
				const size_t from = std::min(at + inst.raw.disp.offset, off.size());
				const size_t to   = std::min(from + 4, off.size());
				if (!unchanged(from, to)) {
					if (to == from + 4) {
						return {};
					}
					continue; // cut off and rewritten: keep its bytes checked
				}
				mask(from, to);
			}
			at += inst.length;
		}
		break;
	}
	return open == 0 || off.size() - open < 16 ? std::vector<int> {} : pattern;
}

// A code cave: every byte the edit writes is int3 padding (Pace v3 code 1 and 2), so it needs only
// padding where it writes; the bytes it keeps (a function's tail, 1-byte stubs) may differ.
bool IsCave(const std::vector<uint8_t>& off, const std::vector<uint8_t>& on) {
	size_t written = 0;
	for (size_t k = 0; k < off.size(); k++) {
		if (on[k] != off[k]) {
			if (off[k] != 0xCC) {
				return false;
			}
			written++;
		}
	}
	return written >= 16;
}

// Counts the places (up to 2) in the module's loaded segments that hold these bytes (-1 matches any
// byte); `segment` gets the found one's [rva, rva + size).
int FindInModule(const Program& program, const std::vector<int>& bytes, uint64_t* rva,
                 std::pair<uint64_t, uint64_t>* segment_range = nullptr) {
	const auto same = [](uint8_t value, int want) { return want < 0 || value == want; };
	int         count = 0;
	const auto* ehdr  = program.elf->GetEhdr();
	const auto* phdr  = program.elf->GetPhdr();
	for (Elf64_Half index = 0; index < ehdr->e_phnum && count < 2; index++) {
		const auto& segment = phdr[index];
		if (segment.p_type != PT_LOAD || segment.p_filesz < bytes.size()) {
			continue;
		}
		const auto* begin = reinterpret_cast<const uint8_t*>(program.base_vaddr + segment.p_vaddr);
		const auto* end   = begin + segment.p_filesz;
		for (const auto* at = std::search(begin, end, bytes.begin(), bytes.end(), same);
		     at != end && count < 2; at = std::search(at + 1, end, bytes.begin(), bytes.end(), same)) {
			*rva = segment.p_vaddr + static_cast<uint64_t>(at - begin);
			if (segment_range != nullptr) {
				*segment_range = {segment.p_vaddr, segment.p_filesz};
			}
			count++;
		}
	}
	return count;
}

// The changed instruction in `on` that reads far away through [rip+disp32] (an edit that points the game
// at a data constant): where its displacement is and where the instruction ends. The edit may start in the
// middle of an instruction, so the first start that decodes there counts.
struct FarOperand {
	size_t disp;
	size_t end;
};
std::optional<FarOperand> FindFarOperand(const std::vector<uint8_t>& off, const std::vector<uint8_t>& on) {
	for (size_t s = 0; s < std::min<size_t>(16, on.size()); s++) {
		for (const auto at: Reloc::Starts(on.data(), on.size(), s)) {
			ZydisDecodedInstruction inst;
			ZydisDecodedOperand     ops[ZYDIS_MAX_OPERAND_COUNT];
			if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&Reloc::Decoder(), on.data() + at, on.size() - at, &inst, ops))) {
				break;
			}
			const size_t disp = at + inst.raw.disp.offset;
			for (uint8_t k = 0; k < inst.operand_count_visible; k++) {
				if (ops[k].type == ZYDIS_OPERAND_TYPE_MEMORY && ops[k].mem.base == ZYDIS_REGISTER_RIP &&
				    inst.raw.disp.size == 32 && std::llabs(inst.raw.disp.value) > Reloc::NearBytes &&
				    !std::equal(on.begin() + disp, on.begin() + disp + 4, off.begin() + disp)) {
					return FarOperand {disp, at + inst.length};
				}
			}
		}
	}
	return std::nullopt;
}

bool SameConstant(float value, float want) {
	return std::fabs(value - want) <= std::fabs(want) * 0.001f;
}

// Where the module's data that is never written (loaded, neither writable nor code) holds a float of about
// this value: the closest value, then the one nearest to `hint`. Which constant it is does not matter.
std::optional<uint64_t> FindConstant(const Program& program, float want, uint64_t hint) {
	std::optional<uint64_t> best;
	float                   error = 0.0f;
	const auto*             ehdr  = program.elf->GetEhdr();
	const auto*             phdr  = program.elf->GetPhdr();
	for (Elf64_Half index = 0; index < ehdr->e_phnum; index++) {
		const auto& s = phdr[index];
		if (s.p_type != PT_LOAD || (s.p_flags & PF_R) == 0 || (s.p_flags & (PF_W | PF_X)) != 0) {
			continue;
		}
		const auto distance = [&](uint64_t rva) {
			return std::llabs(static_cast<int64_t>(rva) - static_cast<int64_t>(hint));
		};
		for (uint64_t rva = (s.p_vaddr + 3) & ~uint64_t {3}; rva + 4 <= s.p_vaddr + s.p_filesz; rva += 4) {
			float value = 0.0f;
			std::memcpy(&value, reinterpret_cast<const void*>(program.base_vaddr + rva), 4);
			if (!SameConstant(value, want)) {
				continue;
			}
			const float e = std::fabs(value - want);
			if (!best || e < error || (e == error && distance(rva) < distance(*best))) {
				best  = rva;
				error = e;
			}
		}
	}
	return best;
}

// An edit with a "float" (3D resolution): the constant it points at must be there. On another game version the
// code can sit where it was while the data moved, so the displacement is corrected when it reads something else.
// False when this copy has no such constant.
bool PointAtConstant(Write* write, const Program& program) {
	const auto at = FindFarOperand(write->off, write->on);
	if (!at) {
		return true;
	}
	int32_t disp = 0;
	std::memcpy(&disp, write->on.data() + at->disp, 4);
	const uint64_t end    = write->target_address + at->end;
	const uint64_t target = end + static_cast<int64_t>(disp);
	float          value  = 0.0f;
	if (IsInsideProgram(program, target, 4)) {
		std::memcpy(&value, reinterpret_cast<const void*>(target), 4);
		if (SameConstant(value, write->constant)) {
			return true;
		}
	}
	const auto rva = FindConstant(program, write->constant, target - program.base_vaddr);
	if (!rva) {
		::printf("Game cheat: %s: no constant %g in this copy of the game\n", write->mod.c_str(), write->constant);
		return false;
	}
	disp = static_cast<int32_t>(static_cast<int64_t>(program.base_vaddr + *rva) - static_cast<int64_t>(end));
	std::memcpy(write->on.data() + at->disp, &disp, 4);
	::printf("Game cheat: %s: constant %g read at 0x%llx instead of 0x%llx\n", write->mod.c_str(), write->constant,
	         static_cast<unsigned long long>(*rva), static_cast<unsigned long long>(target - program.base_vaddr));
	return true;
}

// Whether an import stub ("jmp [rip+x]" through the import table) stands at `rva`; `name` gets the import's coded name.
bool IsImportStub(const Program& program, uint64_t rva, std::string* name) {
	if (!IsInsideProgram(program, program.base_vaddr + rva, 6)) {
		return false;
	}
	const auto* code = reinterpret_cast<const uint8_t*>(program.base_vaddr + rva);
	if (code[0] != 0xFF || code[1] != 0x25) {
		return false;
	}
	int32_t disp = 0;
	std::memcpy(&disp, code + 2, 4);
	const uint64_t slot = rva + 6 + static_cast<uint64_t>(static_cast<int64_t>(disp));
	name->clear();
	const auto& elf = *program.elf;
	if (elf.GetDynamic() == nullptr) {
		return true;
	}
	const auto* rela    = elf.GetDynValue(DT_OS_JMPREL);
	const auto* size    = elf.GetDynValue(DT_OS_PLTRELSZ);
	const auto* symbols = elf.GetDynValue(DT_OS_SYMTAB);
	const auto* strings = elf.GetDynValue(DT_OS_STRTAB);
	if (rela == nullptr || size == nullptr || symbols == nullptr || strings == nullptr) {
		return true;
	}
	const auto* table = elf.GetDynamicData<const Elf64_Rela*>(rela->d_un.d_ptr);
	const auto* names = elf.GetDynamicData<const char*>(strings->d_un.d_ptr);
	const auto* list  = elf.GetDynamicData<const Elf64_Sym*>(symbols->d_un.d_ptr);
	if (table == nullptr || names == nullptr || list == nullptr) {
		return true;
	}
	for (uint64_t i = 0; i < size->d_un.d_val / sizeof(Elf64_Rela); i++) {
		if (table[i].r_offset == slot) {
			*name = std::string(names + list[table[i].GetSymbol()].st_name).substr(0, 11);
			break;
		}
	}
	return true;
}

// What the last search said about the upscaler check, for the one line that DecideUpscalerMode prints.
std::string g_upscaler_check;

std::string Format(const char* format, ...) {
	char    text[256];
	va_list args;
	va_start(args, format);
	std::vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	return text;
}

// The import that the call at `rva` leads to, in words; `is_import` says whether it is one at all.
std::string CallsWhat(const Program& program, uint64_t rva, bool* is_import) {
	int32_t disp = 0;
	std::memcpy(&disp, reinterpret_cast<const uint8_t*>(program.base_vaddr + rva + 1), 4);
	std::string name;
	*is_import = IsImportStub(program, rva + 5 + static_cast<uint64_t>(static_cast<int64_t>(disp)), &name);
	return !*is_import ? "no import" : name.empty() ? "an import without a name" : "import " + name;
}

// The game's "is there an upscaler" check, "call <import>; test eax, eax; je +0x53", in a copy where it is not found as it
// is. Only near its 01.006 place (code moves by at most 0x128C0 between the versions), and in this order:
// 1. "mov eax, 0" or "mov eax, 1" before the same four bytes: another tool has answered it. No compiler writes that.
// 2. The call with its target open. That leaves 5 bytes to look for, and other code has such places by chance (about one in
//    5 MB), so it counts only as the single one near there, and only when it leads to an import as the 01.006 one does.
// Anything else: not found, nothing is changed. What stays open: when the game's own check was compiled differently and one
// other place near it calls some import, that one is taken. The import's name would tell; 01.006's is not known yet.
bool FindUpscalerCheck(const Program& program, const Write& w, uint64_t* rva,
                       std::pair<uint64_t, uint64_t>* segment_range) {
	constexpr uint64_t UsualShift = 0x20000;
	if (w.off.size() != 9 || w.off[0] != 0xE8) {
		return false;
	}
	struct Place {
		uint64_t                      rva;
		std::pair<uint64_t, uint64_t> segment;
	};
	std::vector<Place> answered;
	std::vector<Place> calls;
	const auto*        ehdr = program.elf->GetEhdr();
	const auto*        phdr = program.elf->GetPhdr();
	for (Elf64_Half index = 0; index < ehdr->e_phnum; index++) {
		const auto& s = phdr[index];
		if (s.p_type != PT_LOAD || (s.p_flags & PF_X) == 0) {
			continue;
		}
		const uint64_t from = std::max(s.p_vaddr, w.source_address - std::min(w.source_address, UsualShift));
		const uint64_t to   = std::min(s.p_vaddr + s.p_filesz, w.source_address + UsualShift + w.off.size());
		for (uint64_t at = from; at + w.off.size() <= to; at++) {
			const auto* here = reinterpret_cast<const uint8_t*>(program.base_vaddr + at);
			if (std::memcmp(here + 5, w.off.data() + 5, 4) != 0) {
				continue;
			}
			if (here[0] == 0xB8 && here[1] <= 1 && here[2] == 0 && here[3] == 0 && here[4] == 0) {
				answered.push_back({at, {s.p_vaddr, s.p_filesz}});
			} else if (here[0] == 0xE8) {
				calls.push_back({at, {s.p_vaddr, s.p_filesz}});
			}
		}
	}
	const Place* it = nullptr;
	if (answered.size() == 1) {
		it               = &answered[0];
		g_upscaler_check = Format("the game's check at 0x%llx was answered by another tool", static_cast<unsigned long long>(it->rva));
	} else if (!answered.empty()) {
		g_upscaler_check = Format("%zu places near the game's check were answered by another tool", answered.size());
	} else {
		size_t imports = 0;
		for (const auto& place: calls) {
			bool       is_import = false;
			const auto what      = CallsWhat(program, place.rva, &is_import);
			imports += is_import ? 1 : 0;
			::printf("Game cheat scan: %s: a place like it at 0x%llx, %lld bytes away, calls %s\n", w.mod.c_str(),
			         static_cast<unsigned long long>(place.rva),
			         static_cast<long long>(place.rva) - static_cast<long long>(w.source_address), what.c_str());
			if (calls.size() == 1 && is_import) {
				it               = &place;
				g_upscaler_check = Format("the game's check at 0x%llx calls %s", static_cast<unsigned long long>(place.rva), what.c_str());
			}
		}
		if (it == nullptr) {
			g_upscaler_check = Format("%zu places like the game's check, %zu of them call an import", calls.size(), imports);
		}
	}
	if (it == nullptr) {
		return false;
	}
	*rva           = it->rva;
	*segment_range = it->segment;
	return true;
}

// Another game version: a feature whose code moved is applied at the new place when every one of
// its byte checks is found exactly once (each edit may have moved by its own amount) and every new
// relative operand still lands right (patchReloc.h: decoded with Zydis; jumps between the feature's
// own edits are corrected, near targets move with their function, a far one blocks the feature).
// An edit not found as is may be found with its calls' and jumps' targets left open (MaskRelative):
// then it must sit at the same shift as one of the feature's exactly found edits, and keeps the
// game's own bytes where the check was open (01.004: "No crowd animation" starts with a call).
// An edit too short to look for, or found more than once, is taken where its nearest exactly found
// neighbour in the feature (within 64 KiB) says, if its bytes are there. An "optional" one that is still
// missing is left out; it takes nothing else with it.
// Not so the game's "is there an upscaler" check without the PS5 Pro mode: on a base PS5 the game's own answer
// can be no, and the other upscaling edits would then send its picture to an upscaler it never set up. All of
// them or none there, and the check has a search of its own (FindUpscalerCheck).
bool RelocateFeature(Plan* plan, const Program& program, const std::string& name, size_t first,
                     std::vector<int64_t>* shifts) {
	struct Found {
		size_t                        index;
		uint64_t                      rva;
		std::pair<uint64_t, uint64_t> segment;
		std::vector<int>              mask; // non-empty: found only with relative targets open
		int                           count = 0;
		bool                          cave  = false;
		bool                          sure  = false; // placed by a neighbour or by bytes no compiler makes
	};
	constexpr size_t   MinSearched = 8; // shorter edits are only taken beside a neighbour
	std::vector<Found> found;
	bool               movable = true;
	for (size_t i = first; i < plan->writes.size(); i++) {
		const auto& write = plan->writes[i];
		if (FeatureOf(write.mod) != name) {
			continue;
		}
		if (IsZero(write.off) || write.off.size() < 4) {
			movable = false;
			continue;
		}
		// Logged for every edit, so a log from another version is enough to write its patch file.
		Found f {i, 0, {}, {}, 0, false, false};
		if (write.off.size() < MinSearched) {
			found.push_back(f);
			continue;
		}
		int   count = FindInModule(program, std::vector<int>(write.off.begin(), write.off.end()), &f.rva,
		                           &f.segment);
		if (count == 0) {
			f.mask = MaskRelative(write.off, write.on);
			count  = f.mask.empty() ? 0 : FindInModule(program, f.mask, &f.rva, &f.segment);
		}
		const auto d = static_cast<int64_t>(f.rva - write.source_address);
		if (count == 1 && std::find(shifts->begin(), shifts->end(), d) == shifts->end()) {
			shifts->push_back(d);
		}
		::printf("Game cheat scan: %s at 0x%llx: %s\n", write.mod.c_str(),
		         static_cast<unsigned long long>(write.source_address),
		         count == 0   ? "not found"
		         : count == 1 ? ("found once" + std::string(f.mask.empty() ? "" : " with call targets open") +
		                         ", " + std::to_string(d) + " bytes away")
		                            .c_str()
		                      : "found more than once");
		f.count = count;
		found.push_back(f);
	}
	const auto shift = [&](const Found& g) {
		return static_cast<int64_t>(g.rva) - static_cast<int64_t>(plan->writes[g.index].source_address);
	};
	for (auto& f: found) {
		const auto& w = plan->writes[f.index];
		if (f.count == 1 || IsCave(w.off, w.on)) {
			continue;
		}
		const Found* neighbour = nullptr; // not "near": a macro in Windows' headers
		auto         distance  = [&](const Found& g) {
			return std::llabs(static_cast<int64_t>(plan->writes[g.index].source_address) -
			                  static_cast<int64_t>(w.source_address));
		};
		for (const auto& g: found) {
			if (g.count == 1 && !g.cave && !g.sure && g.mask.empty() && distance(g) <= Reloc::NearBytes &&
			    (neighbour == nullptr || distance(g) < distance(*neighbour))) {
				neighbour = &g;
			}
		}
		if (neighbour == nullptr) {
			continue;
		}
		const size_t n    = w.off.size();
		auto         fits = [&](int64_t rva, const std::vector<int>& bytes) {
			const auto& seg = neighbour->segment;
			if (rva < static_cast<int64_t>(seg.first) ||
			    static_cast<uint64_t>(rva) + n > seg.first + seg.second) {
				return false;
			}
			const auto* here = reinterpret_cast<const uint8_t*>(program.base_vaddr + static_cast<uint64_t>(rva));
			for (size_t k = 0; k < n; k++) {
				if (bytes[k] >= 0 && here[k] != bytes[k]) {
					return false;
				}
			}
			return std::none_of(found.begin(), found.end(), [&](const Found& g) {
				return g.count == 1 && g.rva < static_cast<uint64_t>(rva) + n &&
				       static_cast<uint64_t>(rva) < g.rva + plan->writes[g.index].off.size();
			});
		};
		// Exactly beside the neighbour, else (longer edits) the only fit within 512 bytes of there.
		const int64_t want   = static_cast<int64_t>(w.source_address) + shift(*neighbour);
		auto          locate = [&](const std::vector<int>& bytes) -> std::optional<int64_t> {
			if (fits(want, bytes)) {
				return want;
			}
			std::optional<int64_t> only;
			for (int64_t d = -512; d <= 512 && n >= MinSearched; d++) {
				if (fits(want + d, bytes)) {
					if (only) {
						return std::nullopt;
					}
					only = want + d;
				}
			}
			return only;
		};
		auto at = locate(std::vector<int>(w.off.begin(), w.off.end()));
		f.mask.clear();
		if (!at) {
			f.mask = MaskRelative(w.off, w.on);
			at     = f.mask.empty() ? std::nullopt : locate(f.mask);
		}
		if (at) {
			f.rva     = static_cast<uint64_t>(*at);
			f.segment = neighbour->segment;
			f.count   = 1;
			f.sure    = true;
			::printf("Game cheat scan: %s: beside %s, %lld bytes away\n", w.mod.c_str(),
			         plan->writes[neighbour->index].mod.c_str(), static_cast<long long>(shift(f)));
		}
	}
	std::vector<size_t> left_out;
	for (auto& f: found) {
		const auto& w = plan->writes[f.index];
		if (f.count == 1 || !w.optional) {
			continue;
		}
		if (name == "DLSS" && Common::BaseModeChosen()) {
			if (FindUpscalerCheck(program, w, &f.rva, &f.segment)) {
				const auto* here = reinterpret_cast<const uint8_t*>(program.base_vaddr + f.rva);
				f.mask.assign(here, here + w.off.size()); // the bytes expected there: all of this call
				f.count = 1;
				f.sure  = true;
			}
			continue; // not found: the whole feature is left out
		}
		// "call check; test eax, eax" that some dumps have as "mov eax, 0; test eax, eax": no compiler
		// writes that, so one such place in the whole game is the one.
		if (w.off.size() >= MinSearched && w.off[0] == 0xE8 && w.on[0] == 0xB8) {
			std::vector<int> stub(w.off.begin(), w.off.end());
			stub[0] = 0xB8;
			std::fill(stub.begin() + 1, stub.begin() + 5, 0);
			if (FindInModule(program, stub, &f.rva, &f.segment) == 1) {
				f.mask  = stub;
				f.count = 1;
				f.sure  = true;
				::printf("Game cheat scan: %s: patched by another tool at 0x%llx\n", w.mod.c_str(),
				         static_cast<unsigned long long>(f.rva));
				continue;
			}
		}
		::printf("Game cheat: %s is not in this copy of the game, the rest works without it\n", w.mod.c_str());
		left_out.push_back(f.index);
	}
	found.erase(std::remove_if(found.begin(), found.end(),
	                           [&](const Found& f) {
		                           return std::find(left_out.begin(), left_out.end(), f.index) != left_out.end();
	                           }),
	            found.end());
	// A cave not found as is goes to the shift of a found edit (exactly found ones first) when there is
	// padding wherever it writes, else to the padding in that edit's segment nearest to there that no
	// other edit uses; it keeps the game's own bytes where it does not write.
	for (auto& f: found) {
		const auto& w = plan->writes[f.index];
		if (f.count != 0 || !IsCave(w.off, w.on)) {
			continue;
		}
		const size_t n    = w.off.size();
		auto         fits = [&](uint64_t rva, const std::pair<uint64_t, uint64_t>& seg) {
			if (rva < seg.first || rva + n > seg.first + seg.second) {
				return false;
			}
			const auto* here = reinterpret_cast<const uint8_t*>(program.base_vaddr + rva);
			for (size_t k = 0; k < n; k++) {
				if (w.on[k] != w.off[k] && here[k] != 0xCC) {
					return false;
				}
			}
			return true;
		};
		auto place = [&](uint64_t rva, const std::pair<uint64_t, uint64_t>& seg) {
			f.rva     = rva;
			f.segment = seg;
			f.count   = 1;
			f.cave    = true;
			f.mask.assign(n, 0xCC);
			for (size_t k = 0; k < n; k++) {
				f.mask[k] = w.on[k] == w.off[k] ? -1 : 0xCC;
			}
		};
		for (int pass = 0; pass < 2 && f.count == 0; pass++) {
			for (const auto& g: found) {
				if (g.count != 1 || g.cave || g.mask.empty() != (pass == 0)) {
					continue;
				}
				const uint64_t rva = static_cast<uint64_t>(static_cast<int64_t>(w.source_address) + shift(g));
				if (fits(rva, g.segment)) {
					place(rva, g.segment);
					::printf("Game cheat scan: %s: padding at the shift of %s, %lld bytes away\n", w.mod.c_str(),
					         plan->writes[g.index].mod.c_str(), static_cast<long long>(shift(f)));
					break;
				}
			}
		}
		const auto g = std::find_if(found.begin(), found.end(),
		                            [](const Found& x) { return x.count == 1 && !x.cave; });
		if (f.count != 0 || g == found.end()) {
			continue;
		}
		auto used = [&](uint64_t rva) {
			for (size_t i = 0; i < plan->writes.size(); i++) {
				const auto& o  = plan->writes[i];
				const auto  at = std::find_if(found.begin(), found.end(), [&](const Found& x) { return x.index == i; });
				const uint64_t start = at != found.end() && at->count == 1 ? at->rva : o.source_address;
				if (i != f.index && start < rva + n && rva < start + o.on.size()) {
					return true;
				}
			}
			return false;
		};
		const auto     want = static_cast<int64_t>(w.source_address) + shift(*g);
		uint64_t       best = 0;
		int64_t        dist = INT64_MAX;
		for (uint64_t rva = (g->segment.first + 15) & ~uint64_t {15}; rva + n <= g->segment.first + g->segment.second;
		     rva += 16) {
			const int64_t d = std::llabs(static_cast<int64_t>(rva) - want);
			if (d < dist && fits(rva, g->segment) && !used(rva)) {
				best = rva, dist = d;
			}
		}
		if (dist != INT64_MAX) {
			place(best, g->segment);
			::printf("Game cheat scan: %s: padding at 0x%llx, %lld bytes from the shift of %s\n", w.mod.c_str(),
			         static_cast<unsigned long long>(best), static_cast<long long>(best) - static_cast<long long>(want),
			         plan->writes[g->index].mod.c_str());
		}
	}
	for (const auto& f: found) {
		movable = movable && f.count == 1;
	}
	if (found.empty() || !movable) {
		return false;
	}
	for (const auto& f: found) {
		// Found only with targets open: trusted when another found edit (not a cave placed there)
		// sits at the same shift, or alone with at least 24 fixed bytes, or alone within the distance
		// code moves between this game's versions (at most 0x128C0 from 01.004 to 01.006).
		constexpr int64_t UsualShift = 0x20000;
		if (f.mask.empty() || f.cave || f.sure || std::llabs(shift(f)) <= UsualShift) {
			continue;
		}
		const auto fixed = std::count_if(f.mask.begin(), f.mask.end(), [](int b) { return b >= 0; });
		if (fixed < 24 && std::none_of(found.begin(), found.end(), [&](const Found& g) {
			    return g.index != f.index && !g.cave && shift(g) == shift(f);
		    })) {
			::printf("Game cheat not moved: %s (%s found only with call targets open, %lld fixed bytes and "
			         "no other edit at its shift)\n",
			         name.c_str(), plan->writes[f.index].mod.c_str(), static_cast<long long>(fixed));
			return false;
		}
	}
	auto delta_at = [&](uint64_t old) -> std::optional<int64_t> {
		for (const auto& f: found) {
			const auto& w = plan->writes[f.index];
			if (old >= w.source_address && old < w.source_address + w.off.size()) {
				return static_cast<int64_t>(f.rva) - static_cast<int64_t>(w.source_address);
			}
		}
		return std::nullopt;
	};
	// The constant an edit points at moved on its own ("float").
	auto target_delta = [&](const Write& w, uint64_t old) -> std::optional<int64_t> {
		if (const auto d = delta_at(old); d || w.constant == 0.0f ||
		                                  std::llabs(static_cast<int64_t>(old) -
		                                             static_cast<int64_t>(w.source_address)) <= Reloc::NearBytes) {
			return d;
		}
		const auto now = FindConstant(program, w.constant, old);
		return now ? std::optional<int64_t>(static_cast<int64_t>(*now) - static_cast<int64_t>(old)) : std::nullopt;
	};
	std::vector<std::vector<uint8_t>> fixed;
	std::vector<std::vector<uint8_t>> checks; // the bytes now expected at the new place
	for (const auto& f: found) {
		const auto& w   = plan->writes[f.index];
		auto        on  = w.on;
		auto        off = w.off;
		std::string why;
		const auto* seg = reinterpret_cast<const uint8_t*>(program.base_vaddr + f.segment.first);
		if (!f.mask.empty()) {
			const auto* here = reinterpret_cast<const uint8_t*>(program.base_vaddr + f.rva);
			off.assign(here, here + w.off.size());
			for (size_t k = 0; k < on.size(); k++) {
				on[k] = f.mask[k] < 0 ? off[k] : on[k];
			}
		}
		checks.push_back(off);
		if (!Reloc::Fix(on, off, w.source_address, f.rva, seg, f.segment.first, f.segment.second,
		                [&](uint64_t old) { return target_delta(w, old); }, &why)) {
			::printf("Game cheat not moved: %s (%s at 0x%llx)\n", name.c_str(), why.c_str(),
			         static_cast<unsigned long long>(w.source_address));
			return false;
		}
		fixed.push_back(std::move(on));
	}
	for (size_t k = 0; k < found.size(); k++) {
		auto& w = plan->writes[found[k].index];
		if (found[k].rva != w.source_address) {
			::printf("Game cheat moved: %s at 0x%llx -> 0x%llx%s\n", w.mod.c_str(),
			         static_cast<unsigned long long>(w.source_address),
			         static_cast<unsigned long long>(found[k].rva),
			         fixed[k] != w.on ? " (relative operands corrected)" : "");
		}
		w.source_address = found[k].rva;
		w.on             = std::move(fixed[k]);
		w.off            = std::move(checks[k]);
	}
	for (const auto i: left_out) {
		auto& w = plan->writes[i];
		plan->mod_names.erase(std::remove(plan->mod_names.begin(), plan->mod_names.end(), w.mod),
		                      plan->mod_names.end());
		w.off.clear(); // DropMismatchedFeatures takes it out (the loop there holds indexes)
		w.on.clear();
	}
	return true;
}

// Another game version where a feature could not be moved: for each of its edits that differs, the
// best partial match of its byte check within 64 KiB of every shift seen on this copy (and 0), with
// 64 bytes around it; for a cave the bytes at each shift. One player log is then enough to write
// that version's edits by hand.
void LogPortHelp(const Program& program, const std::vector<Write>& writes, std::vector<int64_t> shifts) {
	constexpr int64_t Window = 0x10000;
	constexpr size_t  Around = 64;
	if (std::find(shifts.begin(), shifts.end(), 0) == shifts.end()) {
		shifts.push_back(0);
	}
	const auto* ehdr    = program.elf->GetEhdr();
	const auto* phdr    = program.elf->GetPhdr();
	auto        segment = [&](int64_t rva, std::pair<uint64_t, uint64_t>* range) {
		for (Elf64_Half index = 0; index < ehdr->e_phnum; index++) {
			const auto& s = phdr[index];
			if (s.p_type == PT_LOAD && rva >= static_cast<int64_t>(s.p_vaddr) &&
			    rva < static_cast<int64_t>(s.p_vaddr + s.p_filesz)) {
				*range = {s.p_vaddr, s.p_vaddr + s.p_filesz};
				return true;
			}
		}
		return false;
	};
	auto hex = [&](uint64_t from, uint64_t to) {
		std::string out;
		char        b[3];
		for (const auto* at = reinterpret_cast<const uint8_t*>(program.base_vaddr + from);
		     at < reinterpret_cast<const uint8_t*>(program.base_vaddr + to); at++) {
			std::snprintf(b, sizeof(b), "%02X", *at);
			out += b;
		}
		return out;
	};
	for (const auto& w: writes) {
		const uint64_t here = program.base_vaddr + w.source_address;
		if (IsZero(w.off) || w.off.size() < 8 ||
		    (IsInsideProgram(program, here, w.off.size()) &&
		     std::memcmp(reinterpret_cast<const void*>(here), w.off.data(), w.off.size()) == 0)) {
			continue;
		}
		const size_t n = w.off.size();
		if (IsCave(w.off, w.on)) {
			for (const auto s: shifts) {
				std::pair<uint64_t, uint64_t> r;
				const int64_t                 at = static_cast<int64_t>(w.source_address) + s;
				if (segment(at, &r) && static_cast<uint64_t>(at) + n <= r.second) {
					::printf("Game cheat port: %s (cave) at shift %lld holds %s\n", w.mod.c_str(),
					         static_cast<long long>(s), hex(at, at + n).c_str());
				}
			}
			continue;
		}
		auto pattern = MaskRelative(w.off, w.on);
		if (pattern.empty()) {
			pattern.assign(w.off.begin(), w.off.end());
		}
		const auto fixed = std::count_if(pattern.begin(), pattern.end(), [](int b) { return b >= 0; });
		int        best  = -1;
		int        ties  = 0;
		uint64_t   best_at = 0;
		for (const auto s: shifts) {
			std::pair<uint64_t, uint64_t> r;
			const int64_t                 center = static_cast<int64_t>(w.source_address) + s;
			if (!segment(center, &r)) {
				continue;
			}
			const uint64_t from = std::max<int64_t>(static_cast<int64_t>(r.first), center - Window);
			const uint64_t to   = std::min<int64_t>(static_cast<int64_t>(r.second - n), center + Window);
			for (uint64_t at = from; at <= to; at++) {
				const auto* b     = reinterpret_cast<const uint8_t*>(program.base_vaddr + at);
				int         score = 0;
				for (size_t k = 0; k < n; k++) {
					score += pattern[k] >= 0 && b[k] == pattern[k] ? 1 : 0;
				}
				if (score > best) {
					best = score, best_at = at, ties = 0;
				} else if (score == best && at != best_at) {
					ties++;
				}
			}
		}
		if (best < 0) {
			continue;
		}
		std::pair<uint64_t, uint64_t> r;
		segment(static_cast<int64_t>(best_at), &r);
		const uint64_t from = std::max<uint64_t>(r.first, best_at - std::min<uint64_t>(best_at, Around));
		const uint64_t to   = std::min<uint64_t>(r.second, best_at + n + Around);
		::printf("Game cheat port: %s at 0x%llx: best %d of %lld at 0x%llx (%lld bytes away%s), bytes from 0x%llx: %s\n",
		         w.mod.c_str(), static_cast<unsigned long long>(w.source_address), best,
		         static_cast<long long>(fixed), static_cast<unsigned long long>(best_at),
		         static_cast<long long>(best_at) - static_cast<long long>(w.source_address),
		         ties > 0 ? (", " + std::to_string(ties) + " ties").c_str() : "",
		         static_cast<unsigned long long>(from), hex(from, to).c_str());
	}
}

// Pace v3 for the game versions before 01.006, known to work there: the same clock patch (real frame
// time, at most 2 steps a frame) with its code in a zero area. From the UFC 6 cheats for 01.004.000
// and 01.005.000 by github.com/Danteh3-lab/kytyps5-2player-patch. Used when the cheat file's Pace v3
// does not fit this copy and every byte check of the version's rows matches.
struct KnownEdit {
	const char* version;
	uint64_t    address;
	const char* off;
	const char* on;
};
constexpr KnownEdit KnownPace[] = {
	    {"01.004.000", 0x7ED8640, "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "4D89EC4C2B63384C89E0488B4B20488D14094839D0480F4FC24885C0480F4EC1488945C0488D7DC8488945C8E9F8CA15F8"},
	    {"01.004.000", 0x7ED86C0, "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "488B7B28BE01000000488B07FF10482B4338488B4B20488D14094839D0480F4FC24885C0480F4EC1488945C0C4C17A104704E99ECC15F8"},
	    {"01.004.000", 0x35156, "488B43204D89EC4C2B6338488D7DC8488945C8", "E9E534EA079090909090909090909090909090"},
	    {"01.004.000", 0x3517B, "488B4320", "488B45C0"},
	    {"01.004.000", 0x3538F, "C4C17A104704", "E92C33EA0790"},
	    {"01.005.000", 0x7EE9D00, "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "4D89EC4C2B63384C89E0488B4B20488D14094839D0480F4FC24885C0480F4EC1488945C0488D7DC8488945C8E938B414F8"},
	    {"01.005.000", 0x7EE9D80, "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000", "488B7B28BE01000000488B07FF10482B4338488B4B20488D14094839D0480F4FC24885C0480F4EC1488945C0C4C17A104704E9DEB514F8"},
	    {"01.005.000", 0x35156, "488B43204D89EC4C2B6338488D7DC8488945C8", "E9A54BEB079090909090909090909090909090"},
	    {"01.005.000", 0x3517B, "488B4320", "488B45C0"},
	    {"01.005.000", 0x3538F, "C4C17A104704", "E9EC49EB0790"},
};

std::vector<uint8_t> FromHex(const char* text) {
	std::vector<uint8_t> out;
	for (; text[0] != 0 && text[1] != 0; text += 2) {
		out.push_back(static_cast<uint8_t>(std::stoi(std::string(text, 2), nullptr, 16)));
	}
	return out;
}

// Puts the known Pace v3 rows for this game version in place of the cheat file's, if they all fit.
bool UseKnownPace(Plan* plan, const Program& program, size_t first) {
	std::string version;
	SystemContentParamSfoGetString("APP_VER", &version);
	std::vector<Write> rows;
	for (const auto& k: KnownPace) {
		if (version != k.version) {
			continue;
		}
		Write w;
		w.source_address = k.address;
		w.off            = FromHex(k.off);
		w.on             = FromHex(k.on);
		w.mod            = "Pace v3: known " + version;
		// A zero check past the module's end is a code cave in new memory (AllocateCave).
		const uint64_t at     = program.base_vaddr + w.source_address;
		const bool     inside = IsInsideProgram(program, at, w.off.size());
		if ((inside || !IsZero(w.off)) &&
		    (!inside || std::memcmp(reinterpret_cast<const void*>(at), w.off.data(), w.off.size()) != 0)) {
			::printf("Game cheat: known Pace v3 for %s does not fit at 0x%llx\n", version.c_str(),
			         static_cast<unsigned long long>(k.address));
			return false;
		}
		rows.push_back(std::move(w));
	}
	if (rows.empty()) {
		return false;
	}
	plan->writes.erase(std::remove_if(plan->writes.begin() + static_cast<ptrdiff_t>(first), plan->writes.end(),
	                                  [](const Write& w) { return FeatureOf(w.mod) == "Pace v3"; }),
	                   plan->writes.end());
	plan->writes.insert(plan->writes.end(), rows.begin(), rows.end());
	::printf("Game cheat: Pace v3 from the known %s edits (%zu)\n", version.c_str(), rows.size());
	return true;
}

bool DropMismatchedFeatures(Plan* plan, const Program& program) {
	auto                     feature = FeatureOf;
	const size_t             hooks = plan->log_hooks.size();
	std::vector<std::string> bad;
	for (size_t i = 0; i < plan->writes.size(); i++) {
		auto& write = plan->writes[i];
		if (IsZero(write.off)) {
			continue;
		}
		const uint64_t address = program.base_vaddr + write.source_address;
		const auto*    bytes   = reinterpret_cast<const uint8_t*>(address);
		const bool     inside  = IsInsideProgram(program, address, write.off.size());
		if (inside && std::memcmp(bytes, write.off.data(), write.off.size()) == 0) {
			continue;
		}
		if (inside && std::memcmp(bytes, write.on.data(), write.on.size()) == 0) {
			write.off = write.on;
			continue;
		}
		// Another tool patched this site differently (a dump with "mov eax, 0" over the upscaler
		// check): every byte the edit keeps still matches and only bytes it overwrites differ, so
		// the edit still fits. At least 4 kept bytes, so a moved function does not pass.
		if (inside && i >= hooks && write.on.size() == write.off.size()) {
			size_t kept = 0;
			bool   fits = true;
			for (size_t k = 0; k < write.off.size() && fits; k++) {
				if (write.on[k] == write.off[k]) {
					kept++;
					fits = bytes[k] == write.off[k];
				}
			}
			if (fits && kept >= 4) {
				::printf("Game cheat: %s at 0x%llx was patched by another tool, overwriting it\n",
				         write.mod.c_str(), static_cast<unsigned long long>(write.source_address));
				write.off.assign(bytes, bytes + write.off.size());
				continue;
			}
		}
		if (i < hooks) {
			return false;
		}
		bad.push_back(feature(write.mod));
	}
	std::sort(bad.begin(), bad.end());
	bad.erase(std::unique(bad.begin(), bad.end()), bad.end());
	std::vector<int64_t> shifts;
	bad.erase(std::remove_if(bad.begin(), bad.end(),
	                         [&](const std::string& name) {
		                         if (name == "Pace v3") {
			                         // KYTY_OLD_VERSION_PACE=0: without the speed fix on another game version,
			                         // to find out whether it is what crashes or freezes there (fights then
			                         // run slow below 60 FPS).
			                         if (const char* env = KYTY_GETENV("KYTY_OLD_VERSION_PACE");
			                             env != nullptr && std::strcmp(env, "0") == 0) {
				                         ::printf("Game cheat: Pace v3 left out (KYTY_OLD_VERSION_PACE=0)\n");
				                         return false;
			                         }
			                         // The general move is tried on a copy too, only for the log (a
			                         // later version has no known rows).
			                         Plan probe = *plan;
			                         const bool moved = RelocateFeature(&probe, program, name, hooks, &shifts);
			                         if (UseKnownPace(plan, program, hooks)) {
				                         return true;
			                         }
			                         if (moved) {
				                         *plan = std::move(probe);
			                         }
			                         return moved;
		                         }
		                         return RelocateFeature(plan, program, name, hooks, &shifts);
	                         }),
	          bad.end());
	auto is_bad = [&](const std::string& mod) {
		return std::find(bad.begin(), bad.end(), feature(mod)) != bad.end();
	};
	std::vector<Write> missed;
	std::copy_if(plan->writes.begin() + static_cast<ptrdiff_t>(hooks), plan->writes.end(),
	             std::back_inserter(missed), [&](const Write& write) { return is_bad(write.mod); });
	LogPortHelp(program, missed, shifts);
	plan->writes.erase(std::remove_if(plan->writes.begin() + static_cast<ptrdiff_t>(hooks),
	                                  plan->writes.end(),
	                                  [&](const Write& write) { return is_bad(write.mod) || write.off.empty(); }),
	                   plan->writes.end());
	for (const auto& name: plan->mod_names) {
		if (is_bad(name)) {
			::printf("Game cheat skipped: %s (its bytes differ in this copy of the game)\n",
			         name.c_str());
		}
	}
	if (is_bad("DLSS") && Common::BaseModeChosen()) {
		// main.cpp asks FindUpscalerEdits first and keeps the PS5 Pro mode then, so a start does not get here.
		::printf("Game cheat: the upscaling edits do not fit this copy of the game without the PS5 Pro mode\n");
	} else if (is_bad("DLSS")) {
		// make_pro_patch.py: in PS5 Pro mode without these edits the game crashed in its own code.
		::printf("Game cheat: the PS5 Pro upscaling edits do not fit this copy of the game: PS5 Pro mode may "
		         "crash, turn it off if it does\n");
	}
	plan->mod_names.erase(
	    std::remove_if(plan->mod_names.begin(), plan->mod_names.end(), is_bad),
	    plan->mod_names.end());
	return plan->writes.size() > hooks;
}

bool Matches(Plan* plan, const Program& program, uint64_t* source_base) {
	const auto anchor = std::find_if(plan->writes.begin(), plan->writes.end(),
	                                 [](const Write& write) { return !IsZero(write.off); });
	if (anchor == plan->writes.end() || program.mapped_size < anchor->off.size()) {
		return false;
	}

	const auto* ehdr = program.elf->GetEhdr();
	const auto* phdr = program.elf->GetPhdr();
	for (Elf64_Half index = 0; index < ehdr->e_phnum; index++) {
		const auto& segment = phdr[index];
		if ((segment.p_type != PT_LOAD && segment.p_type != PT_OS_RELRO) ||
		    segment.p_filesz < anchor->off.size()) {
			continue;
		}

		const auto* begin = reinterpret_cast<const uint8_t*>(program.base_vaddr + segment.p_vaddr);
		const auto* end   = begin + segment.p_filesz;
		for (auto* current = begin; current < end;) {
			const auto* found = std::search(current, end, anchor->off.begin(), anchor->off.end());
			if (found == end) {
				break;
			}
			const auto rva = static_cast<uint64_t>(found - begin) + segment.p_vaddr;
			if (anchor->source_address >= rva) {
				*source_base = anchor->source_address - rva;
				if (TranslateAndValidate(plan, program, *source_base)) {
					return true;
				}
			}
			current = found + 1;
		}
	}
	return false;
}

void ReleaseCaves(std::vector<uint64_t>* cave_pages) {
	for (auto page = cave_pages->rbegin(); page != cave_pages->rend(); ++page) {
		EXIT_IF(!Libs::LibKernel::Memory::FreeGuestMemory(*page, kPageSize));
	}
	cave_pages->clear();
}

bool AllocateCave(Plan* plan, const Program& program, std::string* error) {
	std::vector<uint64_t> pages;
	for (const auto& write: plan->writes) {
		if (IsInsideProgram(program, write.target_address, write.off.size())) {
			continue;
		}
		if (!IsZero(write.off)) {
			return Fail(error, "non-zero write is outside the matched module");
		}

		const auto write_end = write.target_address + write.off.size();
		for (auto page = write.target_address & ~(kPageSize - 1); page < write_end;
		     page += kPageSize) {
			if (std::find(pages.begin(), pages.end(), page) == pages.end()) {
				pages.push_back(page);
			}
		}
	}

	for (const auto page: pages) {
		const auto allocated = Libs::LibKernel::Memory::AllocateRuntimeMemory(
		    page, kPageSize, Common::VirtualMemory::Mode::ExecuteReadWrite, "game_cheat_code_cave",
		    true);
		if (allocated != page) {
			if (allocated != 0) {
				Libs::LibKernel::Memory::FreeGuestMemory(allocated, kPageSize);
			}
			ReleaseCaves(&plan->cave_pages);
			return Fail(error, "could not allocate code-cave page");
		}
		plan->cave_pages.push_back(page);
	}
	return true;
}

bool ApplyWrites(Plan* plan, const Program& program, std::string* error) {
	if (!AllocateCave(plan, program, error)) {
		return false;
	}

	for (int external = 1; external >= 0; external--) {
		for (const auto& write: plan->writes) {
			if (static_cast<int>(
			        !IsInsideProgram(program, write.target_address, write.on.size())) != external) {
				continue;
			}
			std::memcpy(reinterpret_cast<void*>(write.target_address), write.on.data(),
			            write.on.size());
			if (!Common::VirtualMemory::FlushInstructionCache(write.target_address,
			                                                  write.on.size())) {
				return Fail(error, "could not finalize cheat write");
			}
			if (IsPssrQualityPatch(write.on)) {
				g_pssr_quality_site.store(write.target_address, std::memory_order_release);
			}
		}
	}
	return true;
}

} // namespace

bool Apply(const std::filesystem::path& plan_path, Program* main_program,
           const std::vector<Program*>& programs) {
	Plan        plan;
	std::string error;
	if (!LoadPlan(plan_path, &plan, &error) || !ValidateGame(plan, main_program, &error)) {
		::printf("Game cheat error: %s\n", error.c_str());
		return false;
	}
	if (plan.writes.empty()) {
		return true;
	}

	g_pending_plan = std::make_unique<Plan>(std::move(plan));
	for (auto* program: programs) {
		if (!ApplyPending(program)) {
			return false;
		}
		if (g_pending_plan == nullptr) {
			return true;
		}
	}
	::printf("Game cheat: waiting for the matching module\n");
	return true;
}

namespace {

// UFC 6 game-speed meter, so a play log shows how fast the game's own time moved (all on by default,
// KYTY_GAME_SPEED=0: off). Times are ns (the clocks' step is 1e9 / rate: 16666666 at 60).
//
// 1. The clock Pace v3 patches (eboot 0x35100, the same in 01.004-01.006) stores the game time it
// advances this tick at [r14+8] (the fixed step [rbx+0x20] without Pace v3; the guest-clock time
// since the last tick, at most 2 steps, with it) and the guest-clock time since the last tick
// ([rbx+0x38] = last tick) beside it. A jump after those stores adds both to counters.
// 2. The game has more clock classes (0x458e660/760/860: real time, fixed step, paced; 0x2a46810;
// others) that Pace v3 does not touch. Every one converts its advance with 0x14ff390 (rdi = &time,
// xmm0 = scale), so a hook on that function's entry sums time x scale per return address: which
// clock code ran in a window and how much game time it handed out.
struct GameSpeed {
	uint64_t advance;  // game time the ticks advanced
	uint64_t real;     // guest-clock time between the ticks
	uint64_t ticks;
	uint64_t clamped;  // ticks that advanced less than the real time (Pace v3: a frame over 2 steps)
	uint64_t fixed;    // ticks that advanced exactly the fixed step (frame-tied)
	uint64_t switches; // ticks on another clock object (rbx) than the tick before
	uint64_t clock;    // the last tick's clock object
	uint64_t step;     // the last tick's fixed step, [rbx+0x20]
	uint64_t overflow; // 0x14ff390 calls from more return addresses than Sites has
	uint64_t pad[7];
	struct Site {
		uint64_t ret; // return address, 0 = free
		uint64_t calls;
		double   time; // sum of time x scale, ns
	} sites[32];
};
GameSpeed*  g_speed       = nullptr;
uint64_t    g_speed_base  = 0;
const char* g_speed_patch = "";

void InstallGameSpeed(const Program* program) {
	using namespace Xbyak::util;
	const char* env = KYTY_GETENV("KYTY_GAME_SPEED");
	if (program == nullptr || program->base_vaddr == 0 || (env != nullptr && std::strcmp(env, "0") == 0)) {
		return;
	}
	const uint64_t base = program->base_vaddr;
	const auto     is   = [&](uint64_t offset, std::initializer_list<uint8_t> bytes) {
        return IsInsideProgram(*program, base + offset, bytes.size()) &&
               std::memcmp(reinterpret_cast<const void*>(base + offset), bytes.begin(), bytes.size()) == 0;
	};
	// Mode 0/1 tick: mov [r14+8], rax; mov [r14+0x10], r12; mov [r14+0x18], r12 (rax advance, r12 real).
	// Mode 2 tick: sub rax, [rbx+0x38]; lea rdi, [rbp-0x38] (then rax real; the advance is at [r14+8]).
	// 0x14ff390 entry: push rbp; mov rbp, rsp; push r15; push r14.
	constexpr uint64_t A = 0x3517F, AEnd = 0x3518B, B = 0x353CA, BEnd = 0x353D2;
	// The converter is where the clock code calls it (0x14ff390 in 01.006): in another version another function,
	// starting with the same common bytes, may lie at that address, and the hook would break it.
	const auto called = [&](uint64_t at) -> uint64_t {
		int32_t offset = 0;
		if (!is(at, {0xE8})) {
			return 0;
		}
		std::memcpy(&offset, reinterpret_cast<const void*>(base + at + 1), 4);
		return at + 5 + static_cast<int64_t>(offset);
	};
	const uint64_t C = called(0x35173), CEnd = C + 8;
	if (C == 0 || C != called(0x3539D) || !is(A, {0x49, 0x89, 0x46, 0x08, 0x4D, 0x89, 0x66, 0x10, 0x4D, 0x89, 0x66, 0x18}) ||
	    !is(B, {0x48, 0x2B, 0x43, 0x38, 0x48, 0x8D, 0x7D, 0xC8}) ||
	    !is(C, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56})) {
		std::string title;
		if (!SystemContentParamSfoGetString("TITLE_ID", &title) || title == "PPSA23566") {
			::printf("Game speed meter: off (the UFC 6 clock code differs in this game)\n");
		}
		return;
	}
	// Pace v3's three clock hooks: in place (jmp, mov rax, [rbp-0x40], jmp), or the game's own code.
	const bool hooked   = is(0x35156, {0xE9}) && is(0x3517B, {0x48, 0x8B, 0x45, 0xC0}) && is(0x3538F, {0xE9});
	const bool original = is(0x35156, {0x48, 0x8B, 0x43, 0x20}) && is(0x3517B, {0x48, 0x8B, 0x43, 0x20}) &&
	                      is(0x3538F, {0xC4, 0xC1, 0x7A, 0x10, 0x47, 0x04});
	g_speed_patch = hooked ? "active" : original ? "missing" : "partial";

	constexpr uint64_t Size = 0x4000;
	constexpr uint64_t Code = 0x1000; // counters below, code above
	static_assert(sizeof(GameSpeed) <= Code);
	const uint64_t memory = Libs::LibKernel::Memory::AllocateRuntimeMemory(
	    (base + program->mapped_size + Size - 1) & ~(Size - 1), Size,
	    Common::VirtualMemory::Mode::ExecuteReadWrite, "game_speed_meter");
	if (memory == 0) {
		::printf("Game speed meter: off (no memory for its code)\n");
		return;
	}
	auto* speed = reinterpret_cast<GameSpeed*>(memory);
	*speed      = {};
	const auto at = [](const void* field) { return qword[rip + field]; };
	uint64_t   stub_a = 0;
	uint64_t   stub_b = 0;
	uint64_t   stub_c = 0;
	{
		Xbyak::ClearError();
		Xbyak::CodeGenerator c(Size - Code, reinterpret_cast<void*>(memory + Code));
		const auto           count = [&](const Xbyak::Reg64& advance, const Xbyak::Reg64& real) {
            Xbyak::Label full, moved, same;
            c.add(at(&speed->advance), advance);
            c.add(at(&speed->real), real);
            c.inc(at(&speed->ticks));
            c.cmp(advance, real);
            c.jge(full);
            c.inc(at(&speed->clamped));
            c.L(full);
            c.cmp(advance, qword[rbx + 0x20]);
            c.jne(moved);
            c.inc(at(&speed->fixed));
            c.L(moved);
            c.cmp(at(&speed->clock), rbx);
            c.je(same);
            c.mov(at(&speed->clock), rbx);
            c.inc(at(&speed->switches));
            c.L(same);
		};
		const auto a = c.getCurr<uint64_t>();
		c.mov(qword[r14 + 8], rax);
		c.mov(qword[r14 + 0x10], r12);
		c.mov(qword[r14 + 0x18], r12);
		count(rax, r12);
		c.mov(rax, qword[rbx + 0x20]); // rax is dead here (its next use is a load)
		c.mov(at(&speed->step), rax);
		c.jmp(reinterpret_cast<const void*>(base + AEnd));

		const auto b = c.getCurr<uint64_t>();
		c.sub(rax, qword[rbx + 0x38]);
		c.mov(rdi, qword[r14 + 8]); // rdi is set by the lea below
		count(rdi, rax);
		c.mov(rdi, qword[rbx + 0x20]);
		c.mov(at(&speed->step), rdi);
		c.lea(rdi, qword[rbp - 0x38]);
		c.jmp(reinterpret_cast<const void*>(base + BEnd));

		// 0x14ff390 entry (arguments rdi and xmm0 only, so rax, rcx, r10, r11 and xmm1 are free): find or
		// take the return address's slot, add 1 call and [rdi] x xmm0. ponytail: linear scan of 32
		// slots, a few ns a call; a hash if the game ever calls this thousands of times a frame.
		const auto  cc = c.getCurr<uint64_t>();
		Xbyak::Label scan, next, take, hit, full, done;
		c.mov(r10, qword[rsp]);
		c.lea(r11, at(&speed->sites[0]));
		c.mov(ecx, 32);
		c.L(scan);
		c.mov(rax, qword[r11]);
		c.cmp(rax, r10);
		c.je(hit);
		c.test(rax, rax);
		c.jz(take);
		c.L(next);
		c.add(r11, sizeof(GameSpeed::Site));
		c.dec(ecx);
		c.jnz(scan);
		c.L(full);
		c.inc(at(&speed->overflow));
		c.jmp(done);
		c.L(take);
		c.lock();
		c.cmpxchg(qword[r11], r10); // rax = 0: claim the free slot; else rax = its new owner
		c.je(hit);
		c.cmp(rax, r10);
		c.jne(next);
		c.L(hit);
		c.inc(qword[r11 + 8]);
		c.vcvtsi2sd(xmm1, xmm1, qword[rdi]);
		c.vmulsd(xmm1, xmm1, xmm0);
		c.vaddsd(xmm1, xmm1, qword[r11 + 16]);
		c.vmovsd(qword[r11 + 16], xmm1);
		c.L(done);
		c.push(rbp);
		c.mov(rbp, rsp);
		c.push(r15);
		c.push(r14);
		c.jmp(reinterpret_cast<const void*>(base + CEnd));
		stub_a = a;
		stub_b = b;
		stub_c = cc;
	}
	(void)Common::VirtualMemory::FlushInstructionCache(memory, Size);

	const auto jump_a = ModLog::Stub::Jump(base + A, stub_a, AEnd - A);
	const auto jump_b = ModLog::Stub::Jump(base + B, stub_b, BEnd - B);
	const auto jump_c = ModLog::Stub::Jump(base + C, stub_c, CEnd - C);
	if (Xbyak::GetError() != 0 || stub_c == 0 || jump_a.empty() || jump_b.empty() || jump_c.empty()) {
		Libs::LibKernel::Memory::FreeGuestMemory(memory, Size);
		::printf("Game speed meter: off (its code could not be placed)\n");
		return;
	}
	g_speed      = speed;
	g_speed_base = base;
	const auto put = [base](uint64_t offset, const std::vector<uint8_t>& jump) {
		std::memcpy(reinterpret_cast<void*>(base + offset), jump.data(), jump.size());
		(void)Common::VirtualMemory::FlushInstructionCache(base + offset, jump.size());
	};
	put(A, jump_a);
	put(B, jump_b);
	put(C, jump_c);
	::printf("Game speed meter: on (clock pace patch %s)\n", g_speed_patch);
}

} // namespace

std::string GameSpeedLine() {
	if (g_speed == nullptr) {
		return {};
	}
	const auto read = [](const uint64_t& field) { return *reinterpret_cast<const volatile uint64_t*>(&field); };
	constexpr int   N = 6;
	static uint64_t last[N] {};
	const uint64_t  now[N] = {read(g_speed->advance), read(g_speed->real),  read(g_speed->ticks),
	                          read(g_speed->clamped), read(g_speed->fixed), read(g_speed->switches)};
	uint64_t        d[N];
	for (int i = 0; i < N; i++) {
		d[i]    = now[i] - last[i];
		last[i] = now[i];
	}
	char line[320];
	if (d[2] == 0) {
		std::snprintf(line, sizeof(line), "  game-speed: no game clock ticks, patch=%s\n", g_speed_patch);
	} else {
		const auto advance = static_cast<double>(static_cast<int64_t>(d[0])) / 1e9;
		const auto real    = static_cast<double>(static_cast<int64_t>(d[1])) / 1e9;
		std::snprintf(line, sizeof(line),
		              "  game-speed: game advanced %.1f s in %.1f s real (%.1f%%), ticks=%llu, clamped=%llu, "
		              "fixed-step=%llu, step=%.2fms, clock-changes=%llu, patch=%s\n",
		              advance, real, real > 0.0 ? 100.0 * advance / real : 0.0,
		              static_cast<unsigned long long>(d[2]), static_cast<unsigned long long>(d[3]),
		              static_cast<unsigned long long>(d[4]), static_cast<double>(read(g_speed->step)) / 1e6,
		              static_cast<unsigned long long>(d[5]), g_speed_patch);
	}
	std::string text = line;
	// Every clock's conversion call (0x14ff390) in this window: call site, calls, time x scale handed out.
	static uint64_t last_calls[32] {};
	static double   last_time[32] {};
	std::string     sites;
	for (int i = 0; i < 32; i++) {
		const auto& site = g_speed->sites[i];
		const auto  ret  = read(site.ret);
		if (ret == 0) {
			break;
		}
		const auto   calls = read(site.calls);
		const double time  = *reinterpret_cast<const volatile double*>(&site.time);
		if (calls != last_calls[i]) {
			std::snprintf(line, sizeof(line), " 0x%llx n=%llu %.1fs", static_cast<unsigned long long>(ret - 5 - g_speed_base),
			              static_cast<unsigned long long>(calls - last_calls[i]), (time - last_time[i]) / 1e9);
			sites += line;
		}
		last_calls[i] = calls;
		last_time[i]  = time;
	}
	if (const auto overflow = read(g_speed->overflow); overflow != 0) {
		sites += " other-sites-total=" + std::to_string(overflow);
	}
	if (!sites.empty()) {
		text += "  game-clocks:" + sites + "\n";
	}
	return text;
}

// ASTRO BOT 01.007.000 picks its render size from five modes (0: 1920x1080, 1 and 2: 2432x1368,
// 3: 3328x1872, 4: 3840x2160) by GPU time; two functions take the mode, one for levels and one
// for the galaxy map. With KYTY_ASTRO_FIXED_RESOLUTION=1 the window size chosen for the game fixes
// the mode instead: up to 1080 lines 1080p, up to 1440 lines 2432x1368, above 3840x2160. Off by
// default: the same patch is a cheat file (_Patches/PPSA21564.json, chosen in the launcher).
void ApplyBuiltIn(Program* main_program) {
	InstallGameSpeed(main_program);
	std::string title_id;
	std::string version;
	const char* enabled = KYTY_GETENV("KYTY_ASTRO_FIXED_RESOLUTION");
	if (enabled == nullptr || std::strcmp(enabled, "1") != 0 || main_program == nullptr ||
	    main_program->base_vaddr == 0 || !SystemContentParamSfoGetString("TITLE_ID", &title_id) ||
	    !SystemContentParamSfoGetString("APP_VER", &version) || title_id != "PPSA21564" ||
	    version != "01.007.000") {
		return;
	}
	const auto    height = Config::GetScreenHeight();
	const uint8_t mode   = height <= 1080 ? 0 : height <= 1440 ? 1 : 4;
	static constexpr const char* Sizes[5] = {"1920x1080", "2432x1368", "2432x1368", "3328x1872",
	                                         "3840x2160"};
	struct Site {
		uint64_t             offset;
		std::vector<uint8_t> off;
		std::vector<uint8_t> on;
	};
	const Site sites[] = {
	    // Levels: mov eax, [rbp - 0x220] -> mov eax, mode; nop.
	    {0x70cfeda, {0x8b, 0x85, 0xe0, 0xfd, 0xff, 0xff}, {0xb8, mode, 0x00, 0x00, 0x00, 0x90}},
	    // Galaxy map: cmp r12d, 4; ja (the mode check) -> mov r12d, mode.
	    {0x73be6dd, {0x41, 0x83, 0xfc, 0x04, 0x77, 0x31}, {0x41, 0xbc, mode, 0x00, 0x00, 0x00}},
	};
	for (const auto& site: sites) {
		const auto address = main_program->base_vaddr + site.offset;
		if (!IsInsideProgram(*main_program, address, site.off.size()) ||
		    std::memcmp(reinterpret_cast<const void*>(address), site.off.data(), site.off.size()) !=
		        0) {
			KYTY_INTERNAL_PRINTF("Built-in patch: ASTRO BOT fixed render resolution skipped (code at "
			                     "0x%llx differs, e.g. changed by a cheat file)\n",
			                     static_cast<unsigned long long>(site.offset));
			return;
		}
	}
	for (const auto& site: sites) {
		const auto address = main_program->base_vaddr + site.offset;
		std::memcpy(reinterpret_cast<void*>(address), site.on.data(), site.on.size());
		(void)Common::VirtualMemory::FlushInstructionCache(address, site.on.size());
	}
	KYTY_INTERNAL_PRINTF("Built-in patch applied: ASTRO BOT fixed render resolution %s (window "
	                     "height %u)\n",
	                     Sizes[mode], height);
	std::fflush(stdout);
}

bool ApplyPending(Program* program) {
	uint64_t source_base = 0;
	if (g_pending_plan == nullptr || program == nullptr || program->elf == nullptr) {
		return true;
	}
	if (!Matches(g_pending_plan.get(), *program, &source_base)) {
		if (!Common::EqualNoCase(program->file_name.filename().string(), g_pending_plan->process)) {
			return true;
		}
		LogMismatch(*g_pending_plan, *program);
		if (!DropMismatchedFeatures(g_pending_plan.get(), *program) ||
		    !TranslateAndValidate(g_pending_plan.get(), *program, 0)) {
			::printf("Game cheat: no mods applied\n");
			return true;
		}
		source_base = 0;
	}
	::printf("Game cheat: matched %s with source base 0x%llx (loaded at 0x%llx)\n",
	         program->file_name.filename().string().c_str(),
	         static_cast<unsigned long long>(source_base),
	         static_cast<unsigned long long>(program->base_vaddr));

	auto& writes = g_pending_plan->writes;
	writes.erase(std::remove_if(writes.begin(), writes.end(),
	                            [&](Write& write) {
		                            return write.constant != 0.0f && !PointAtConstant(&write, *program);
	                            }),
	             writes.end());

	std::string error;
	if (!ApplyWrites(g_pending_plan.get(), *program, &error)) {
		ReleaseCaves(&g_pending_plan->cave_pages);
		g_pending_plan.reset();
		::printf("Game cheat error: %s\n", error.c_str());
		return false;
	}

	for (const auto& name: g_pending_plan->mod_names) {
		::printf("Successfully applied cheat: %s\n", name.c_str());
	}
	if (auto& hooks = g_pending_plan->log_hooks; !hooks.empty()) {
		for (size_t index = 0; index < hooks.size(); index++) {
			hooks[index].target_address = g_pending_plan->writes[index].target_address;
		}
		if (!ModLog::Install(std::move(hooks), g_pending_plan->log_file, program->base_vaddr,
		                     program->base_vaddr + program->mapped_size, &error)) {
			::printf("Game cheat: log hooks not installed: %s\n", error.c_str());
		}
	}
	g_applied_cave_pages = std::move(g_pending_plan->cave_pages);
	g_pending_plan.reset();
	return true;
}

int PssrQuality() noexcept {
	const auto site = g_pssr_quality_site.load(std::memory_order_acquire);
	return site == 0 ? -1 : *reinterpret_cast<const volatile uint8_t*>(site + 1);
}

void SetPssrQuality(int quality) noexcept {
	const auto site = g_pssr_quality_site.load(std::memory_order_acquire);
	if (site == 0 || quality < 0 || quality > 5) {
		return;
	}
	// One byte of the immediate: a guest thread sees either the old or the new mode.
	*reinterpret_cast<volatile uint8_t*>(site + 1) = static_cast<uint8_t>(quality);
	(void)Common::VirtualMemory::FlushInstructionCache(site + 1, 1);
	::printf("Game patch: PSSR quality mode %d\n", quality);
	std::fflush(stdout);
}

UpscalerEdits FindUpscalerEdits(const std::filesystem::path& plan_path, const std::filesystem::path& eboot) {
	Plan        plan;
	std::string error;
	g_upscaler_check = "the patch file has no upscaler edits";
	if (plan_path.empty() || !LoadPlan(plan_path, &plan, &error)) {
		return UpscalerEdits::None;
	}
	plan.log_hooks.clear();
	plan.writes.erase(std::remove_if(plan.writes.begin(), plan.writes.end(),
	                                 [](const Write& w) { return FeatureOf(w.mod) != "DLSS"; }),
	                  plan.writes.end());
	plan.mod_names.erase(std::remove_if(plan.mod_names.begin(), plan.mod_names.end(),
	                                    [](const std::string& mod) { return FeatureOf(mod) != "DLSS"; }),
	                     plan.mod_names.end());
	const size_t edits = plan.writes.size();
	if (edits == 0) {
		return UpscalerEdits::None;
	}
	g_upscaler_check = "the game's eboot.bin cannot be read";
	if (!Common::File::IsFileExisting(eboot)) {
		return UpscalerEdits::Missing;
	}
	Program program;
	program.file_name = eboot;
	program.elf       = std::make_unique<Elf64>();
	program.elf->Open(eboot);
	if (!program.elf->IsValid()) {
		return UpscalerEdits::Missing;
	}
	const auto* ehdr = program.elf->GetEhdr();
	const auto* phdr = program.elf->GetPhdr();
	uint64_t    size = 0;
	for (Elf64_Half i = 0; i < ehdr->e_phnum; i++) {
		if (phdr[i].p_type == PT_LOAD || phdr[i].p_type == PT_OS_RELRO) {
			size = std::max(size, phdr[i].p_vaddr + phdr[i].p_filesz);
		}
	}
	constexpr uint64_t MostCode = uint64_t {1} << 30u; // UFC 6 has 0.16 GiB
	if (size == 0 || size > MostCode) {
		return UpscalerEdits::Missing;
	}
	const auto image = std::make_unique<uint8_t[]>(size);
	for (Elf64_Half i = 0; i < ehdr->e_phnum; i++) {
		if ((phdr[i].p_type == PT_LOAD || phdr[i].p_type == PT_OS_RELRO) && phdr[i].p_filesz != 0) {
			program.elf->LoadSegment(reinterpret_cast<uint64_t>(image.get()) + phdr[i].p_vaddr, phdr[i].p_offset,
			                         phdr[i].p_filesz);
		}
	}
	program.base_vaddr  = reinterpret_cast<uint64_t>(image.get());
	program.mapped_size = size;
	uint64_t source_base = 0;
	g_upscaler_check     = "the game's check is as in 01.006";
	const bool fit = Matches(&plan, program, &source_base) ||
	                 (DropMismatchedFeatures(&plan, program) && plan.writes.size() == edits &&
	                  TranslateAndValidate(&plan, program, 0));
	for (const auto& w: plan.writes) { // the import it asks, on every start: known then, the next build can compare it
		if (fit && w.off.size() == 9 && w.off[0] == 0xE8) {
			const uint64_t at        = w.target_address - program.base_vaddr;
			bool           is_import = false;
			const auto     what      = CallsWhat(program, at, &is_import);
			g_upscaler_check = Format("the game's check at 0x%llx calls %s", static_cast<unsigned long long>(at), what.c_str());
		} else if (fit && w.off.size() == 9 && w.on[0] == 0xB8) {
			g_upscaler_check = Format("the game's check at 0x%llx was answered by another tool",
			                          static_cast<unsigned long long>(w.target_address - program.base_vaddr));
		}
	}
	return fit ? UpscalerEdits::Fit : UpscalerEdits::Missing;
}

void DecideUpscalerMode(const std::filesystem::path& plan_path, const std::filesystem::path& eboot) {
	if (FindUpscalerEdits(plan_path, eboot) != UpscalerEdits::Missing) {
		::printf("Upscaler without PS5 Pro mode: on (%s)\n", g_upscaler_check.c_str());
	} else {
		KYTY_FORCE_SWITCH("KYTY_TRINITY_MODE", "1");
		::printf("Upscaler without PS5 Pro mode: not found, PS5 Pro mode kept (not all of the upscaler's edits fit this copy of the "
		         "game; %s)\n", g_upscaler_check.c_str());
	}
	std::fflush(stdout);
}

// The cheat file as JSON; not an object when there is none or it cannot be read.
static Json ReadPlanFile(const std::filesystem::path& plan_path) {
	if (plan_path.empty()) {
		return {};
	}
	std::ifstream file(plan_path, std::ios::binary);
	if (!file) {
		return {};
	}
	return Json::parse(file, nullptr, false);
}

void Clear() {
	ModLog::Flush();
	if (g_pending_plan != nullptr) {
		ReleaseCaves(&g_pending_plan->cave_pages);
	}
	g_pending_plan.reset();
	ReleaseCaves(&g_applied_cave_pages);
}

std::string TitleId(const std::filesystem::path& plan_path) {
	const auto root = ReadPlanFile(plan_path);
	if (!root.is_object() || !root.contains("id") || !root["id"].is_string()) {
		return {};
	}
	return root["id"].get<std::string>();
}

uint32_t TimestampScale(const std::filesystem::path& plan_path) {
	const auto root = ReadPlanFile(plan_path);
	if (!root.is_object() || !root.contains("mods") || !root["mods"].is_array()) {
		return 0;
	}
	for (const auto& mod: root["mods"]) {
		if (!mod.is_object() || !mod.value("enabled", true) || !mod.contains("gpu_timestamp_scale") ||
		    !mod["gpu_timestamp_scale"].is_number_unsigned()) {
			continue;
		}
		const auto scale = mod["gpu_timestamp_scale"].get<uint32_t>();
		if (scale >= 25 && scale <= 1000) {
			return scale;
		}
	}
	return 0;
}

} // namespace Loader::GamePatch
