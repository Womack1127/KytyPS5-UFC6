// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Whether PORTHEON runs the engine (the credit line at the game's start depends on it).
#include "common/hostLauncher.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <vector>

using Common::HostLauncher;
using Common::HostProcess;

namespace {

bool Launchers() {
	const std::vector<HostProcess> processes {
	    {4, 0, "System"},
	    {100, 90, "explorer.exe"}, // Its parent is gone.
	    {200, 100, "PORTHEON.exe"},
	    {201, 200, "pythonw.exe"},
	    {300, 200, "UFC 6.exe"},         // PORTHEON's launcher itself.
	    {301, 201, "kyty_emulator.exe"}, // Through a helper of its own.
	    {210, 100, "portheon-7.6.exe"},
	    {302, 210, "UFC6.exe"},
	    {400, 100, "UFC6-Launcher.exe"},
	    {401, 400, "kyty_emulator.exe"}, // This project's launcher.
	    {402, 200, "UFC6-Launcher.exe"}, // This project's launcher, opened from PORTHEON's.
	    {403, 402, "kyty_emulator.exe"},
	    {500, 100, "kyty_emulator.exe"}, // By hand.
	    {600, 601, "a.exe"},
	    {601, 600, "b.exe"},             // A circle of ids used again.
	    {700, 999, "kyty_emulator.exe"}, // The launcher has closed.
	};
	const struct {
		uint32_t     id;
		HostLauncher expected;
	} cases[] = {{300, HostLauncher::Portheon}, {301, HostLauncher::Portheon}, {302, HostLauncher::Portheon},
	             {401, HostLauncher::Own},      {403, HostLauncher::Own},      {500, HostLauncher::Unknown},
	             {600, HostLauncher::Unknown},  {700, HostLauncher::Unknown},  {12345, HostLauncher::Unknown}};
	for (const auto& test: cases) {
		if (Common::FindLauncher(processes, test.id) != test.expected) {
			std::fprintf(stderr, "FAILED: process %u\n", test.id);
			return false;
		}
	}
	return true;
}

bool Folders() {
	namespace fs    = std::filesystem;
	const auto root = fs::temp_directory_path() / u8"kyty host launcher tést 試";
	const struct {
		const char*                        name;
		std::initializer_list<const char*> files;
		const char*                        exe;
		bool                               portheon;
	} cases[] = {
	    {"settings", {"games/UFC6/UFC6.ini"}, "games/UFC6/bin/UFC 6.exe", true},
	    {"renamed engine", {"games/UFC6/UFC6.ini"}, "games/UFC6/novo/kyty_emulator.exe", true},
	    {"launcher above", {"PORTHEON.exe"}, "games/UFC6/bin/kyty_emulator.exe", true},
	    {"engine name", {}, "somewhere/UFC 6 novo.exe", true},
	    {"engine name, other case", {}, "somewhere/ufc 6 PARSEC.exe", true},
	    // PORTHEON 7.5's files, one at a time.
	    {"source text", {"SOURCE.txt"}, "engine.exe", true},
	    {"readme text", {"LEIA-ME.txt"}, "engine.exe", true},
	    {"its UFC 6 launcher", {"games/UFC6/UFC6.exe"}, "games/UFC6/x/engine.exe", true},
	    {"its source", {"games/UFC6/src/ufc6.c"}, "games/UFC6/x/engine.exe", true},
	    {"its script", {"portheon.sh"}, "games/UFC6/x/engine.exe", true},
	    {"its notice", {"licenses/NOTICE.txt"}, "games/UFC6/x/engine.exe", true},
	    // This project's release, alone and unpacked into PORTHEON's folder.
	    {"own with a text", {"UFC6-Launcher.exe", "SOURCE.txt"}, "kyty_emulator.exe", false},
	    {"own", {"UFC6-Launcher.exe", "portheon-patch.json", "version.dll"}, "kyty_emulator.exe", false},
	    {"own inside", {"PORTHEON.exe", "games/UFC6/UFC6.ini", "games/UFC6/womack/UFC6-Launcher.exe"},
	     "games/UFC6/womack/kyty_emulator.exe", false},
	    // Its engine by hand, with the game in PORTHEON's folder, and others' folders.
	    {"beside", {"PORTHEON.exe", "games/UFC6/UFC6.ini", "portheon-patch.json"}, "kyty_emulator.exe", false},
	    {"plain", {"portheon-patch.json", "version.dll"}, "kyty/kyty_emulator.exe", false},
	    {"other games folder", {}, "games/UFC6/bin/kyty_emulator.exe", false},
	    {"plain name", {}, "UFC 6/UFC 6.exe", false},
	    {"their launcher elsewhere", {"UFC6/UFC6.exe", "PORTHEON.exe"}, "UFC6/x/engine.exe", false},
	};
	bool ok = !fs::exists(root) || fs::remove_all(root) > 0;
	for (const auto& test: cases) {
		const auto base = root / test.name;
		for (const auto* file: test.files) {
			fs::create_directories((base / file).parent_path());
			std::ofstream(base / file) << "made by PORTHEON 7.5\n";
		}
		const char* const sign = Common::PortheonFolderSign(base / test.exe);
		if ((sign != nullptr) != test.portheon) {
			std::fprintf(stderr, "FAILED: %s: %s\n", test.name, sign != nullptr ? sign : "no sign");
			ok = false;
		}
	}
	fs::remove_all(root);
	return ok && Common::PortheonFolderSign({}) == nullptr;
}

bool Settings() {
	const struct {
		const char*              name;
		std::vector<std::string> settings;
		bool                     portheon;
	} cases[] = {
	    {"nothing", {}, false},
	    {"others", {"PATH=C:\\PORTHEON", "KYTY_TRINITY_MODE=1", "=C:=C:\\", "novalue"}, false},
	    {"7.5", {"KYTY_SHADER_REPLACE=D:\\x\\novo\\shaders-nvidia", "KYTY_WINDOW_TITLE=UFC 6"}, true},
	    {"7.5 AMD", {"KYTY_SHADER_REPLACE=D:\\x\\shaders-amd"}, true},
	    {"window name", {"KYTY_WINDOW_TITLE=UFC 6"}, true},
	    {"its own setting", {"PORTHEON_AUMID=1"}, true},
	    // This project's launcher, also with a window name set by hand.
	    {"own", {"KYTY_OVERLAY_NAME=WOMACK LAUNCHER", "KYTY_SHADER_REPLACE=D:\\UFC6\\shaders"}, false},
	    {"own, named", {"KYTY_WINDOW_TITLE=mine", "KYTY_OVERLAY_NAME=WOMACK LAUNCHER"}, false},
	    {"empty name", {"KYTY_WINDOW_TITLE="}, false},
	};
	for (const auto& test: cases) {
		if ((Common::PortheonSettingSign(test.settings) != nullptr) != test.portheon) {
			std::fprintf(stderr, "FAILED: settings: %s\n", test.name);
			return false;
		}
	}
	return true;
}

} // namespace

int main() {
	if (!Launchers() || !Folders() || !Settings()) {
		return 1;
	}
	if (Common::PortheonSign() != nullptr) { // This test itself.
		std::fprintf(stderr, "FAILED: the test's own folder\n");
		return 1;
	}
	std::puts("host launcher tests passed");
	return 0;
}
