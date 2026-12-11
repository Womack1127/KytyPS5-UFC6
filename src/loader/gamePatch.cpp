#include "loader/gamePatch.h"

#include "common/assert.h"
#include "common/emulatorConfig.h"
#include "common/stringUtils.h"
#include "common/virtualMemory.h"
#include "common/switches.h"
#include "kernel/memory.h"
#include "loader/elf.h"
#include "loader/modLog.h"
#include "loader/patchReloc.h"
#include "loader/runtimeLinker.h"
#include "loader/systemContent.h"

#include <algorithm>
#include <atomic>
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

namespace Loader::GamePatch {

namespace {

constexpr uint64_t kPageSize = 0x4000;

struct Write {
	uint64_t             source_address = 0;
	uint64_t             target_address = 0;
	std::vector<uint8_t> off;
	std::vector<uint8_t> on;
	std::string          mod; // the mod this write belongs to, for the mismatch log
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
			write.mod = name;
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
	if (!SystemContentParamSfoGetString("TITLE_ID", &title_id) ||
	    !Common::EqualNoCase(title_id, plan.title_id)) {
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

// The edit's byte check with the 4 displacement bytes of every call/jmp rel32 and jcc rel32 left
// open (-1): their targets move between game versions by other amounts than the edit. Empty when
// there is none, when the edit changes such bytes or when fewer than 16 fixed bytes remain.
std::vector<int> MaskRelative(const std::vector<uint8_t>& off, const std::vector<uint8_t>& on) {
	std::vector<int> pattern(off.begin(), off.end());
	size_t           open = 0;
	for (size_t i = 0; i < off.size(); i++) {
		size_t disp = 0;
		if (off[i] == 0xE8 || off[i] == 0xE9) {
			disp = i + 1;
		} else if (off[i] == 0x0F && i + 1 < off.size() && (off[i + 1] & 0xF0u) == 0x80u) {
			disp = i + 2;
		}
		if (disp == 0 || disp + 4 > off.size()) {
			continue;
		}
		for (size_t k = disp; k < disp + 4; k++) {
			if (on[k] != off[k]) {
				return {};
			}
			open += pattern[k] >= 0 ? 1 : 0;
			pattern[k] = -1;
		}
	}
	return open == 0 || off.size() - open < 16 ? std::vector<int> {} : pattern;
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

// Another game version: a feature whose code moved is applied at the new place when every one of
// its byte checks is found exactly once (each edit may have moved by its own amount) and every new
// relative operand still lands right (patchReloc.h: decoded with Zydis; jumps between the feature's
// own edits are corrected, near targets move with their function, a far one blocks the feature).
// An edit not found as is may be found with its calls' and jumps' targets left open (MaskRelative):
// then it must sit at the same shift as one of the feature's exactly found edits, and keeps the
// game's own bytes where the check was open (01.004: "No crowd animation" starts with a call).
bool RelocateFeature(Plan* plan, const Program& program, const std::string& name, size_t first) {
	struct Found {
		size_t                        index;
		uint64_t                      rva;
		std::pair<uint64_t, uint64_t> segment;
		std::vector<int>              mask; // non-empty: found only with relative targets open
	};
	std::vector<Found> found;
	bool               movable = true;
	for (size_t i = first; i < plan->writes.size(); i++) {
		const auto& write = plan->writes[i];
		if (FeatureOf(write.mod) != name) {
			continue;
		}
		if (IsZero(write.off) || write.off.size() < 8) {
			movable = false;
			continue;
		}
		// Logged for every edit, so a log from another version is enough to write its patch file.
		Found f {i, 0, {}, {}};
		int   count = FindInModule(program, std::vector<int>(write.off.begin(), write.off.end()), &f.rva,
		                           &f.segment);
		if (count == 0) {
			f.mask = MaskRelative(write.off, write.on);
			count  = f.mask.empty() ? 0 : FindInModule(program, f.mask, &f.rva, &f.segment);
		}
		const auto d = static_cast<int64_t>(f.rva - write.source_address);
		::printf("Game cheat scan: %s at 0x%llx: %s\n", write.mod.c_str(),
		         static_cast<unsigned long long>(write.source_address),
		         count == 0   ? "not found"
		         : count == 1 ? ("found once" + std::string(f.mask.empty() ? "" : " with call targets open") +
		                         ", " + std::to_string(d) + " bytes away")
		                            .c_str()
		                      : "found more than once");
		movable = movable && count == 1;
		found.push_back(f);
	}
	if (found.empty() || !movable) {
		return false;
	}
	for (const auto& f: found) {
		const auto shift = [&](const Found& g) {
			return static_cast<int64_t>(g.rva) - static_cast<int64_t>(plan->writes[g.index].source_address);
		};
		if (!f.mask.empty() && std::none_of(found.begin(), found.end(), [&](const Found& g) {
			    return g.mask.empty() && shift(g) == shift(f);
		    })) {
			::printf("Game cheat not moved: %s (%s found only with call targets open, not at the shift of "
			         "an exactly found edit)\n",
			         name.c_str(), plan->writes[f.index].mod.c_str());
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
		                delta_at, &why)) {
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
	bad.erase(std::remove_if(bad.begin(), bad.end(),
	                         [&](const std::string& name) {
		                         return RelocateFeature(plan, program, name, hooks);
	                         }),
	          bad.end());
	auto is_bad = [&](const std::string& mod) {
		return std::find(bad.begin(), bad.end(), feature(mod)) != bad.end();
	};
	plan->writes.erase(std::remove_if(plan->writes.begin() + static_cast<ptrdiff_t>(hooks),
	                                  plan->writes.end(),
	                                  [&](const Write& write) { return is_bad(write.mod); }),
	                   plan->writes.end());
	for (const auto& name: plan->mod_names) {
		if (is_bad(name)) {
			::printf("Game cheat skipped: %s (its bytes differ in this copy of the game)\n",
			         name.c_str());
		}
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

// ASTRO BOT 01.007.000 picks its render size from five modes (0: 1920x1080, 1 and 2: 2432x1368,
// 3: 3328x1872, 4: 3840x2160) by GPU time; two functions take the mode, one for levels and one
// for the galaxy map. With KYTY_ASTRO_FIXED_RESOLUTION=1 the window size chosen for the game fixes
// the mode instead: up to 1080 lines 1080p, up to 1440 lines 2432x1368, above 3840x2160. Off by
// default: the same patch is a cheat file (_Patches/PPSA21564.json, chosen in the launcher).
void ApplyBuiltIn(Program* main_program) {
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
	}
	::printf("Game cheat: matched %s with source base 0x%llx\n",
	         program->file_name.filename().string().c_str(),
	         static_cast<unsigned long long>(source_base));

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

void Clear() {
	ModLog::Flush();
	if (g_pending_plan != nullptr) {
		ReleaseCaves(&g_pending_plan->cave_pages);
	}
	g_pending_plan.reset();
	ReleaseCaves(&g_applied_cave_pages);
}

uint32_t TimestampScale(const std::filesystem::path& plan_path) {
	if (plan_path.empty()) {
		return 0;
	}
	std::ifstream file(plan_path, std::ios::binary);
	if (!file) {
		return 0;
	}
	const auto root = Json::parse(file, nullptr, false);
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
