#include "common/hostLauncher.h"

#include "common/common.h"

#include <algorithm>
#include <cctype>
#include <string_view>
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

bool StartedByPortheon(std::span<const HostProcess> processes, uint32_t id) {
	const auto find = [&](uint32_t wanted) {
		return std::ranges::find_if(processes, [&](const HostProcess& process) { return process.id == wanted; });
	};
	auto current = find(id);
	// (A few steps only: ids are used again, so a chain of dead parents could run in a circle.)
	for (uint32_t step = 0; step < 8 && current != processes.end() && current->parent != 0; step++) {
		current = find(current->parent);
		if (current == processes.end() || StartsWith(current->name, "ufc6-launcher")) {
			return false;
		}
		if (StartsWith(current->name, "portheon")) {
			return true;
		}
	}
	return false;
}

bool StartedByPortheon() {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	static const bool result = [] {
		std::vector<HostProcess> processes;
		HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		if (snapshot == INVALID_HANDLE_VALUE) {
			return false;
		}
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
		return StartedByPortheon(processes, GetCurrentProcessId());
	}();
	return result;
#else
	return false;
#endif
}

} // namespace Common
