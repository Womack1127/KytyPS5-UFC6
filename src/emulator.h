// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_INCLUDE_EMULATOR_EMULATOR_H_
#define EMULATOR_INCLUDE_EMULATOR_EMULATOR_H_

#include "common/emulatorConfig.h"
#include "common/stringUtils.h"

#include <filesystem>

namespace Emulator {

struct RunOptions {
	Config::ConfigOptions config;
	std::filesystem::path app0_dir;
	std::filesystem::path elf;
	std::filesystem::path game_patch;
	std::filesystem::path frame_replay_dir;
	uint32_t              frame_replay_frames = 0;
	uint32_t              frame_replay_warmup = 30;
};

void Run(const RunOptions& options);
int LoadExec(const char* path, const char* const argv[]);

} // namespace Emulator

#endif /* EMULATOR_INCLUDE_EMULATOR_EMULATOR_H_ */
