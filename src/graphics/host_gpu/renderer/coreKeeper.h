// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COREKEEPER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COREKEEPER_H_

// Windows only; include after <windows.h>.
#include <algorithm>
#include <cstdio>
#include <string>
#include <tlhelp32.h>
#include <unordered_map>
#include <vector>

namespace Libs::Graphics {

// Asks Windows to run the user's other programs on the cores the emulator did not reserve: a program
// on the second half of Thread_Gpu's core makes every function of that thread 30-45% slower (recorded
// fight, 2026-12-12). It sets their default CPU set, a preference that needs no administrator rights;
// processes of other users, elevated ones and those that already have a CPU set are left alone.
// Restore gives every program its old setting back.
class CoreKeeper {
public:
	CoreKeeper(std::vector<ULONG> allowed, std::wstring only)
	    : m_allowed(std::move(allowed)), m_only(std::move(only)) {}
	~CoreKeeper() { Restore(); }
	CoreKeeper(const CoreKeeper&)            = delete;
	CoreKeeper& operator=(const CoreKeeper&) = delete;

	// Programs started since the last call; returns how many were set.
	size_t Update() {
		// An open handle keeps its process id from being used again, so a known id is a known process.
		std::erase_if(m_kept, [](const auto& entry) {
			if (WaitForSingleObject(entry.second, 0) != WAIT_OBJECT_0) {
				return false;
			}
			CloseHandle(entry.second);
			return true;
		});
		HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		if (snapshot == INVALID_HANDLE_VALUE) {
			return 0;
		}
		size_t          added = 0;
		PROCESSENTRY32W entry {};
		entry.dwSize = sizeof(entry);
		for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
			const DWORD id = entry.th32ProcessID;
			if (id == 0 || id == GetCurrentProcessId() || m_kept.contains(id) ||
			    (!m_only.empty() && _wcsicmp(m_only.c_str(), entry.szExeFile) != 0)) {
				continue;
			}
			HANDLE process = OpenProcess(
			    PROCESS_SET_LIMITED_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, id);
			if (process == nullptr) {
				continue;
			}
			// With a set of its own the call fails for want of room, or reports a count.
			ULONG count = 0;
			if (!GetProcessDefaultCpuSets(process, nullptr, 0, &count) || count != 0 ||
			    !SetProcessDefaultCpuSets(process, m_allowed.data(), static_cast<ULONG>(m_allowed.size()))) {
				CloseHandle(process);
				continue;
			}
			m_kept.emplace(id, process);
			added++;
		}
		CloseHandle(snapshot);
		return added;
	}

	void Restore() {
		for (const auto& [id, process]: m_kept) {
			(void)SetProcessDefaultCpuSets(process, nullptr, 0);
			CloseHandle(process);
		}
		m_kept.clear();
	}

	// The cores to allow; applied to the programs already set as well.
	void Allow(std::vector<ULONG> allowed) {
		m_allowed = std::move(allowed);
		for (const auto& [id, process]: m_kept) {
			(void)SetProcessDefaultCpuSets(process, m_allowed.data(), static_cast<ULONG>(m_allowed.size()));
		}
	}

	[[nodiscard]] size_t Count() const { return m_kept.size(); }

private:
	std::vector<ULONG>                m_allowed;
	std::wstring                      m_only;
	std::unordered_map<DWORD, HANDLE> m_kept;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COREKEEPER_H_
