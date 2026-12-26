// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef KYTY_LOADER_GAME_PATCH_H_
#define KYTY_LOADER_GAME_PATCH_H_

#include "common/common.h"

#include <filesystem>
#include <string>
#include <vector>

namespace Loader {

struct Program;

namespace GamePatch {

bool Apply(const std::filesystem::path& plan_path, Program* main_program,
           const std::vector<Program*>& programs);
bool ApplyPending(Program* program);
// Patches the emulator applies by itself for a known game and version (after a cheat file, which
// wins where both touch the same code).
void ApplyBuiltIn(Program* main_program);
void Clear();
// UFC 6 Pro: the PSSR quality mode a cheat file fixed (make_pro_patch.py), which picks the 3D render
// size: 0 Ultra Performance, 1 Performance, 2 Balanced, 3 Quality, 4 Ultra quality, 5 Native (DLAA); -1 without that
// patch. The in-game menu changes it while the game runs.
[[nodiscard]] int PssrQuality() noexcept;
void              SetPssrQuality(int quality) noexcept;
// The GPU timestamp scale an enabled mod of the cheat file asks for (its optional
// "gpu_timestamp_scale" field, 25-1000), or 0: e.g. a fixed-resolution patch that needs the game's
// dynamic resolution on its top step. Read before the game starts.
[[nodiscard]] uint32_t TimestampScale(const std::filesystem::path& plan_path);
// The title ID the cheat file is made for (its "id"), or "" without a readable cheat file. Read before the game
// starts, to know the game when its folder has no sce_sys/param.json.
[[nodiscard]] std::string TitleId(const std::filesystem::path& plan_path);
// UFC 6: how far the game's own clock moved since the last call, as a drain-stats line ("  game-speed: ...");
// empty when the meter is not installed (another game, or KYTY_GAME_SPEED=0).
[[nodiscard]] std::string GameSpeedLine();

} // namespace GamePatch

} // namespace Loader

#endif // KYTY_LOADER_GAME_PATCH_H_
