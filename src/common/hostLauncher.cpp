// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "common/hostLauncher.h"

#include "common/common.h"

#include <algorithm>
#include <cctype>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // IWYU pragma: keep
#include <tlhelp32.h>
#undef min
#undef max
#endif

namespace Common {

static bool StartsWith(std::string_view name, std::string_view lower_start) {
	return name.size() >= lower_start.size() &&
	       std::equal(lower_start.begin(), lower_start.end(), name.begin(), [](char expected, char c) {
		       return expected == static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	       });
}

HostLauncher FindLauncher(std::span<const HostProcess> processes, uint32_t id) {
	const auto find = [&](uint32_t wanted) {
		return std::ranges::find_if(processes, [&](const HostProcess& process) { return process.id == wanted; });
	};
	auto current = find(id);
	// (A few steps only: ids are used again, so a chain of dead parents could run in a circle.)
	for (uint32_t step = 0; step < 8 && current != processes.end() && current->parent != 0; step++) {
		current = find(current->parent);
		if (current == processes.end()) {
			break;
		}
		if (StartsWith(current->name, "ufc6-launcher")) {
			return HostLauncher::Own;
		}
		if (StartsWith(current->name, "portheon")) {
			return HostLauncher::Portheon;
		}
	}
	return HostLauncher::Unknown;
}

// Lower case, for a comparison with ASCII names. (Never through the ANSI code page: a folder can have any name.)
static std::string LowerName(const std::filesystem::path& path) {
	std::string result;
	for (const auto c: path.filename().u8string()) {
		result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
	}
	return result;
}

const char* PortheonFolderSign(const std::filesystem::path& exe) {
	const auto exists = [](const std::filesystem::path& path) {
		std::error_code error;
		return std::filesystem::is_regular_file(path, error);
	};
	const auto folder = exe.parent_path();
	if (exe.empty() || exists(folder / "UFC6-Launcher.exe")) {
		return nullptr;
	}
	for (const std::string_view name: {"ufc 6 novo.exe", "ufc 6 parsec.exe", "ufc 6 compat.exe"}) {
		if (LowerName(exe) == name) {
			return "its name for the engine";
		}
	}
	const auto game  = folder.parent_path(); // games\UFC6
	const auto games = game.parent_path();
	if (LowerName(game) != "ufc6" || LowerName(games) != "games") {
		return nullptr;
	}
	if (exists(game / "UFC6.ini")) {
		return "its settings file UFC6.ini";
	}
	return exists(games.parent_path() / "PORTHEON.exe") ? "PORTHEON.exe" : nullptr;
}

const char* PortheonSign() {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	static const char* const result = []() -> const char* {
		std::vector<HostProcess> processes;
		if (HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); snapshot != INVALID_HANDLE_VALUE) {
			PROCESSENTRY32W entry {};
			entry.dwSize = sizeof(entry);
			for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
				std::string name;
				for (const auto* c = entry.szExeFile; *c != 0; c++) {
					name.push_back(*c < 128 ? static_cast<char>(*c) : '?');
				}
				processes.push_back({entry.th32ProcessID, entry.th32ParentProcessID, std::move(name)});
			}
			CloseHandle(snapshot);
		}
		switch (FindLauncher(processes, GetCurrentProcessId())) {
			case HostLauncher::Portheon: return "its launcher";
			case HostLauncher::Own: return nullptr;
			case HostLauncher::Unknown: break;
		}
		// The launcher has closed, or something else (a restart, a shortcut) started this copy.
		std::wstring path(32768, L'\0');
		path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
		return PortheonFolderSign(path);
	}();
	return result;
#else
	return nullptr;
#endif
}

} // namespace Common
