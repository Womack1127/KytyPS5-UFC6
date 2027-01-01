#ifndef EMULATOR_INCLUDE_EMULATOR_LOADER_SYSTEMCONTENT_H_
#define EMULATOR_INCLUDE_EMULATOR_LOADER_SYSTEMCONTENT_H_

#include "common/abi.h"
#include "common/common.h"
#include "common/stringUtils.h"

#include <cstdint>
#include <filesystem>

namespace Loader {

// UFC 6 has this title ID in every region so far.
inline constexpr char UFC6_TITLE_ID[] = "PPSA23566";

// Reads <game folder>/sce_sys/param.json. When it is missing or broken and the game's eboot.bin is UFC 6's, what it
// would say about the game comes from there; for another game nothing is loaded.
void     SystemContentLoadParamSfo(const std::filesystem::path& file_name);
// The version of UFC 6 in this game folder by the code in its eboot.bin, "" = another game.
std::string SystemContentUfc6Version(const std::filesystem::path& game_folder);
// The game has no param.json of its own (see above).
bool     SystemContentFromCode();
bool     SystemContentParamSfoGetInt(const char* name, int32_t* value);
bool     SystemContentParamSfoGetString(const char* name, std::string* value);
bool     SystemContentParamSfoGetString(const char* name, char* value, size_t value_size);
uint64_t SystemContentGetFlexibleMemorySize();
bool     SystemContentGetIconPath(std::filesystem::path* path);
bool     SystemContentGetChunksNum(uint32_t* num);

} // namespace Loader

#endif /* EMULATOR_INCLUDE_EMULATOR_LOADER_SYSTEMCONTENT_H_ */
