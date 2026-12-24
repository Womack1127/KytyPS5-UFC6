// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef KYTY_COMMON_HOSTLAUNCHER_H_
#define KYTY_COMMON_HOSTLAUNCHER_H_

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>

namespace Common {

// One process of the system, as a process list names it.
struct HostProcess {
	uint32_t    id     = 0;
	uint32_t    parent = 0;
	std::string name; // The exe's file name.
};

enum class HostLauncher : uint8_t { Unknown, Own, Portheon };

// The launcher that started process `id`, itself or through helpers of its own: PORTHEON's
// (PORTHEON*.exe) or this project's (UFC6-Launcher*.exe), whichever is nearer.
[[nodiscard]] HostLauncher FindLauncher(std::span<const HostProcess> processes, uint32_t id);

// Whether the engine `exe` lies in PORTHEON's own folders: the sign that says so, or null. PORTHEON
// keeps an engine in <PORTHEON>\games\UFC6\<bin, novo, ...>, with its settings in games\UFC6\UFC6.ini,
// and names some of its engines in a way nobody else does. (Not a sign: portheon-patch.json, the menu
// overlay's files and version.dll, which come with this project's releases, too.) This project's own
// folder, with its launcher beside the engine, never counts, wherever it was unpacked.
[[nodiscard]] const char* PortheonFolderSign(const std::filesystem::path& exe);

// Both for this process, looked up once: how it shows that PORTHEON runs it, or null. Windows only; null
// elsewhere. For the credit line at the game's start (SystemOverlay): nothing else depends on it.
[[nodiscard]] const char* PortheonSign();

} // namespace Common

#endif // KYTY_COMMON_HOSTLAUNCHER_H_
