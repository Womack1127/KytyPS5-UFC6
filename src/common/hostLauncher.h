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

// This project's own folder: its launcher lies beside the engine, wherever it was unpacked.
[[nodiscard]] bool OwnFolder(const std::filesystem::path& exe);

// Whether the engine `exe` lies in PORTHEON's own folders: the sign that says so, or null. PORTHEON
// (as in its 7.5 package) keeps an engine in <PORTHEON>\games\UFC6\<bin, novo, ...>, with its settings and
// its UFC 6 launcher in games\UFC6, writes about the engine in SOURCE.txt and LEIA-ME.txt beside it, and
// names some of its engines in a way nobody else does. (Not a sign: portheon-patch.json, the menu
// overlay's files and version.dll, which come with this project's releases, too.) This project's own
// folder never counts.
[[nodiscard]] const char* PortheonFolderSign(const std::filesystem::path& exe);

// Whether the engine was started with settings only PORTHEON gives it ("NAME=value", the environment): the
// sign that says so, or null.
[[nodiscard]] const char* PortheonSettingSign(std::span<const std::string> settings);

// All of them for this process, looked up once: how it shows that PORTHEON runs it, or null. Windows only;
// null elsewhere. For the credit notices (SystemOverlay): nothing else depends on it, and nothing leaves
// the PC.
[[nodiscard]] const char* PortheonSign();

} // namespace Common

#endif // KYTY_COMMON_HOSTLAUNCHER_H_
