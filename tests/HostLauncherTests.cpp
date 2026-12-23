// Which launcher started the engine (the credit line at the game's start depends on it).
#include "common/hostLauncher.h"

#include <cstdio>
#include <vector>

using Common::HostProcess;

int main() {
	const std::vector<HostProcess> processes {
	    {4, 0, "System"},
	    {100, 90, "explorer.exe"}, // Its parent is gone.
	    {200, 100, "PORTHEON.exe"},
	    {201, 200, "pythonw.exe"},
	    {300, 200, "kyty_emulator.exe"},       // PORTHEON's launcher itself.
	    {301, 201, "kyty_emulator.exe"},       // Through a helper of its own.
	    {210, 100, "portheon-7.6.exe"},
	    {302, 210, "UFC6.exe"},
	    {400, 100, "UFC6-Launcher.exe"},
	    {401, 400, "kyty_emulator.exe"},       // This project's launcher.
	    {402, 200, "UFC6-Launcher.exe"},       // This project's launcher, opened from PORTHEON's.
	    {403, 402, "kyty_emulator.exe"},
	    {500, 100, "kyty_emulator.exe"},       // By hand.
	    {600, 601, "a.exe"}, {601, 600, "b.exe"}, // A circle of ids used again.
	    {700, 999, "kyty_emulator.exe"},       // The launcher has closed.
	};
	const struct {
		uint32_t id;
		bool     expected;
	} cases[] = {{300, true}, {301, true}, {302, true}, {401, false}, {403, false}, {500, false}, {600, false}, {700, false}, {12345, false}};
	for (const auto& test: cases) {
		if (Common::StartedByPortheon(processes, test.id) != test.expected) {
			std::fprintf(stderr, "FAILED: process %u\n", test.id);
			return 1;
		}
	}
	(void)Common::StartedByPortheon();
	std::puts("host launcher tests passed");
	return 0;
}
