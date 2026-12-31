// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "kernel/modsFolder.h"

#include "common/stringUtils.h"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <initializer_list>
#include <stdexcept>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace Libs::LibKernel::FileSystem {

namespace {

namespace fs = std::filesystem;

constexpr size_t MAX_ENTRIES = 100000; // more is not a mods folder but somebody's drive
constexpr size_t MAX_NAMES   = 20;

std::string SmallLetters(std::string_view text) {
	std::string small(text);
	for (auto& c: small) {
		if (c >= 'A' && c <= 'Z') {
			c = static_cast<char>(c - 'A' + 'a');
		}
	}
	return small;
}

// The game's code runs on this PC as it is, so a mod with such a file is a program.
bool IsGameCode(std::string_view name) {
	const auto small = SmallLetters(name);
	return std::ranges::any_of(std::initializer_list<std::string_view> {"eboot.bin", ".prx", ".sprx", ".self", ".elf"},
	                           [&](std::string_view end) { return small.ends_with(end); });
}

const char* Plural(size_t count, const char* one, const char* more) {
	return count == 1 ? one : more;
}

} // namespace

std::optional<std::string> FolderKey(std::string_view relative) {
	if (relative.find(':') != std::string_view::npos) {
		return std::nullopt;
	}
	std::string key;
	for (size_t start = 0; start <= relative.size();) {
		const auto end  = std::min(relative.find_first_of("/\\", start), relative.size());
		const auto name = relative.substr(start, end - start);
		start           = end + 1;
		if (name.empty() || name == ".") {
			continue;
		}
		if (name == "..") {
			if (key.empty()) {
				return std::nullopt;
			}
			const auto slash = key.rfind('/');
			key.resize(slash == std::string::npos ? 0 : slash);
			continue;
		}
		if (!key.empty()) {
			key += '/';
		}
		key += SmallLetters(name);
	}
	return key;
}

bool IsInFolder(const fs::path& path, const fs::path& folder) {
	auto at = path.begin();
	for (const auto& name: folder) {
		if (name.empty()) {
			continue; // the end of a folder that is written with a '/'
		}
		if (at == path.end() ||
		    SmallLetters(Common::PathToGenericString(*at)) != SmallLetters(Common::PathToGenericString(name))) {
			return false;
		}
		++at;
	}
	return true;
}

std::string LogName(std::string_view name) {
	std::string text(name.substr(0, 256));
	std::ranges::replace_if(text, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; }, '?');
	return text;
}

void ModsFolder::LeaveOut(const std::string& name, const char* why) {
	m_left_out.push_back(LogName(name) + ": " + why);
}

void ModsFolder::Read(const fs::path& folder, const std::string& name, const GamePath& game_path) {
	std::vector<fs::path> names;
	std::error_code       error;
	for (fs::directory_iterator entry(folder, error), end; !error && entry != end; entry.increment(error)) {
		names.push_back(entry->path().filename());
		if (++m_seen > MAX_ENTRIES) {
			throw std::runtime_error("it has too many files");
		}
	}
	if (error) {
		LeaveOut(name.empty() ? "." : name, "this folder cannot be read");
	}
	std::ranges::sort(names);
	for (const auto& part: names) {
		const auto below = (name.empty() ? "" : name + "/") + Common::PathToString(part);
		if (!FolderKey(below)) {
			LeaveOut(below, "a name with ':' is not used");
			continue;
		}
		// Without links the real place is the one that it was found at.
		auto       path   = folder / part;
		const auto target = fs::canonical(path, error);
		if (error) {
			LeaveOut(below, "it cannot be read");
			continue;
		}
		const bool link   = target != path;
		const auto status = fs::status(target, error);
		const auto info   = Common::File::GetInfo(game_path(below));
		if (fs::is_directory(status)) {
			if (link) {
				LeaveOut(below, "a link to a folder is not followed");
			} else if (info && info->is_file) {
				LeaveOut(below, "it is a folder, and the game has a file there");
			} else if (m_file_keys.contains(*FolderKey(below))) {
				LeaveOut(below, "the same name is there already in other letters");
			} else {
				Read(path, below, game_path);
			}
			continue;
		}
		if (link) {
			if (!IsInFolder(target, m_root)) {
				LeaveOut(below, "a link out of the mods folder is not followed");
				continue;
			}
			path = target;
		}
		const auto own = Common::File::GetInfo(path);
		if (!fs::is_regular_file(status) || !own || !own->is_file) {
			LeaveOut(below, "it cannot be read");
			continue;
		}
		if (info && !info->is_file) {
			LeaveOut(below, "it is a file, and the game has a folder there");
			continue;
		}
		const auto key = FolderKey(below);
		if (m_folders.contains(*key) || !m_file_keys.emplace(*key, m_files.size()).second) {
			LeaveOut(below, "the same name is there already in other letters");
			continue;
		}
		auto& file  = m_files.emplace_back();
		file.name   = below;
		file.path   = path;
		file.is_new = !info;
		// The folders on the way to it. One without a file never comes in here, so the game does not see it.
		auto entry = Common::File::DirEntry {Common::PathToString(part), true};
		for (auto up = below;;) {
			const auto slash  = up.rfind('/');
			const auto parent = slash == std::string::npos ? std::string {} : up.substr(0, slash);
			auto [at, added]  = m_folders.try_emplace(*FolderKey(parent));
			auto& entries     = at->second.entries;
			if (std::ranges::none_of(entries, [&](const auto& e) { return SmallLetters(e.name) == SmallLetters(entry.name); })) {
				entries.push_back(entry);
			}
			if (added) {
				at->second.path    = m_root / Common::PathFromUtf8(parent);
				const auto game    = Common::File::GetInfo(game_path(parent));
				at->second.in_game = game && !game->is_file;
			}
			if (!added || parent.empty()) {
				break;
			}
			up             = parent;
			const auto cut = parent.rfind('/');
			entry          = {cut == std::string::npos ? parent : parent.substr(cut + 1), false};
		}
	}
}

void ModsFolder::Print() const {
	const auto added = std::ranges::count_if(m_files, [](const File& f) { return f.is_new; });
	const auto code  = std::ranges::count_if(m_files, [](const File& f) { return IsGameCode(f.name); });
	if (!m_files.empty()) {
		std::printf("mods: %zu %s from the mods folder: %zu in place of the game's own, %zu new to the game\n", m_files.size(),
		            Plural(m_files.size(), "file", "files"), m_files.size() - static_cast<size_t>(added), static_cast<size_t>(added));
		for (size_t i = 0; i < std::min(m_files.size(), MAX_NAMES); i++) {
			std::printf("mods:   %s%s\n", LogName(m_files[i].name).c_str(), m_files[i].is_new ? " (new)" : "");
		}
		if (m_files.size() > MAX_NAMES) {
			std::printf("mods:   and %zu more\n", m_files.size() - MAX_NAMES);
		}
	}
	if (code != 0) {
		std::printf("mods: %zu of them %s program code, which runs on this PC: use it only from somebody you trust\n",
		            static_cast<size_t>(code), Plural(static_cast<size_t>(code), "is", "are"));
	}
	for (size_t i = 0; i < std::min(m_left_out.size(), MAX_NAMES); i++) {
		std::printf("mods: left out: %s\n", m_left_out[i].c_str());
	}
	if (m_left_out.size() > MAX_NAMES) {
		std::printf("mods: left out: %zu more\n", m_left_out.size() - MAX_NAMES);
	}
	std::fflush(stdout);
}

std::shared_ptr<const ModsFolder> ModsFolder::Load(const fs::path& folder, const fs::path& game, const GamePath& game_path) {
	try {
		std::error_code error;
		if (!fs::is_directory(folder, error)) {
			return nullptr;
		}
		auto mods    = std::make_shared<ModsFolder>();
		mods->m_root = fs::canonical(folder);
		if (IsInFolder(fs::canonical(game), mods->m_root)) {
			throw std::runtime_error("the game is in it");
		}
		mods->Read(mods->m_root, {}, game_path);
		mods->Print();
		return mods->m_files.empty() ? nullptr : mods;
	} catch (const fs::filesystem_error& e) { // its own text has the folder's name
		std::printf("mods: the mods folder is not used: error %d\n", e.code().value());
	} catch (const std::exception& e) {
		std::printf("mods: the mods folder is not used: %s\n", e.what());
	}
	std::fflush(stdout);
	return nullptr;
}

ModsFolder::Found ModsFolder::Find(std::string_view relative) const {
	const auto key = FolderKey(relative);
	if (!key) {
		return {};
	}
	const auto last = relative.substr(relative.find_last_of("/\\") + 1);
	if (!last.empty() && last != "." && last != "..") { // "a.bin/" is no file
		if (const auto file = m_file_keys.find(*key); file != m_file_keys.end()) {
			const auto& found = m_files[file->second];
			found.looks.fetch_add(1, std::memory_order_relaxed);
			return {&found, nullptr};
		}
	}
	const auto at = m_folders.find(*key);
	return {nullptr, at != m_folders.end() ? &at->second : nullptr};
}

std::vector<Common::File::DirEntry> ModsFolder::List(const Folder& folder, std::vector<Common::File::DirEntry> game) const {
	std::unordered_set<std::string> have;
	for (const auto& entry: game) {
		have.insert(SmallLetters(entry.name));
	}
	for (const auto& entry: folder.entries) {
		if (!have.contains(SmallLetters(entry.name))) {
			game.push_back(entry);
		}
	}
	return game;
}

} // namespace Libs::LibKernel::FileSystem
