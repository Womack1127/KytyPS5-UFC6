// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_INCLUDE_EMULATOR_KERNEL_MODSFOLDER_H_
#define EMULATOR_INCLUDE_EMULATOR_KERNEL_MODSFOLDER_H_

#include "common/file.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Libs::LibKernel::FileSystem {

// A path below a mount point in one spelling: small letters, one '/' between the names, no "." and "..". Nothing when it
// goes up and out of the folder that it starts in, or names a drive or a stream (':').
std::optional<std::string> FolderKey(std::string_view relative);

// Whether a path is this folder or something in it. Both as std::filesystem::canonical gives them.
bool IsInFolder(const std::filesystem::path& path, const std::filesystem::path& folder);

// Text from the game or a file's name for one line of the log.
std::string LogName(std::string_view name);

// The files of a "mods" folder that stand in for files of the game, or are new to it. The folder is read once, when the
// game's folder is mounted: a look-up touches no disk, and a file that comes later is not seen.
class ModsFolder {
public:
	struct File {
		std::string                   name; // as it is spelled in the mods folder
		std::filesystem::path         path;
		bool                          is_new = false; // the game has no such file
		mutable std::atomic<uint32_t> looks {0};
	};
	struct Folder {
		std::filesystem::path                 path;
		bool                                  in_game = false;
		std::vector<Common::File::DirEntry>   entries; // the mods folder's own
	};
	struct Found {
		const File*   file   = nullptr;
		const Folder* folder = nullptr;
	};
	// Where a path below the mount point is in the game's own folder.
	using GamePath = std::function<std::filesystem::path(const std::string& relative)>;

	// Reads the folder and writes into the log what it has. nullptr when there is nothing to lay over the game: no such
	// folder, or no file in it. "game" is the game's folder (or its .zar) on this PC. Program code is left out unless
	// it is allowed: it would run on this PC with all that the player may do. More entries than max_entries are not a
	// mods folder but somebody's drive.
	static std::shared_ptr<const ModsFolder> Load(const std::filesystem::path& folder, const std::filesystem::path& game,
	                                              const GamePath& game_path, bool allow_code = false, size_t max_entries = 100000);

	[[nodiscard]] Found Find(std::string_view relative) const;
	// The game's entries of a folder, then those that only the mods folder has.
	[[nodiscard]] std::vector<Common::File::DirEntry> List(const Folder& folder, std::vector<Common::File::DirEntry> game) const;

	[[nodiscard]] bool                         CodeAllowed() const { return m_allow_code; }
	[[nodiscard]] const std::filesystem::path& Root() const { return m_root; }
	[[nodiscard]] const std::deque<File>&      Files() const { return m_files; }

private:
	void Read(const std::filesystem::path& folder, const std::string& name, const GamePath& game_path);
	void LeaveOut(const std::string& name, const char* why);
	void Print() const;

	std::filesystem::path                   m_root;
	std::deque<File>                        m_files;
	std::unordered_map<std::string, size_t> m_file_keys;
	std::unordered_map<std::string, Folder> m_folders;
	std::vector<std::string>                m_left_out;
	std::vector<std::string>                m_code; // program code, used or left out
	bool                                    m_allow_code  = false;
	size_t                                  m_max_entries = 0;
	size_t                                  m_seen        = 0;
};

} // namespace Libs::LibKernel::FileSystem

#endif // EMULATOR_INCLUDE_EMULATOR_KERNEL_MODSFOLDER_H_
