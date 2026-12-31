// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The game's folder as the game sees it (MountGameFolder in kernel/fileSystem.cpp): the game cannot change it
// (KYTY_GAME_READONLY), and the files of a "mods" folder stand in for its files (kernel/modsFolder.h, KYTY_MODS,
// KYTY_MODS_DIR). The engine's file system and its streaming paths (libs/libAmpr.cpp) are the real ones; what they need
// from the rest of the engine has stand-ins at the end of this file.
#include "ArchiveTestFixture.h"
#include "common/archive.h"
#include "common/emulatorConfig.h"
#include "common/file.h"
#include "common/logging/log.h"
#include "common/stringUtils.h"
#include "common/subsystems.h"
#include "common/threads.h"
#include "kernel/eventQueue.h"
#include "kernel/fileSystem.h"
#include "kernel/memory.h"
#include "kernel/modsFolder.h"
#include "kernel/pthread.h"
#include "libs/errno.h"
#include "libs/network.h"
#include "loader/symbolDatabase.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace Libs::LibKernelApr {
void InitLibKernel_1_Apr(Loader::SymbolDatabase* symbols);
}
namespace Libs::LibAmpr {
void InitAmpr_1(Loader::SymbolDatabase* symbols);
}

namespace {

namespace fs         = std::filesystem;
namespace FileSystem = Libs::LibKernel::FileSystem;
using namespace Libs::LibKernel;

int         g_failed = 0;
const char* g_case   = "";

// Counts and goes on, so that one run says everything that is wrong.
void Check(bool value, const std::string& text) {
	if (!value) {
		std::fprintf(stderr, "GameFolderTests: %s: %s\n", g_case, text.c_str());
		g_failed++;
	}
}

constexpr int ReadOnly  = 0x0000;
constexpr int WriteOnly = 0x0001;
constexpr int ReadWrite = 0x0002;
constexpr int Append    = 0x0008;
constexpr int Creat     = 0x0200;
constexpr int Trunc     = 0x0400;
constexpr int Excl      = 0x0800;
constexpr int Directory = 0x00020000;

void SetSwitch(const char* name, const std::string& value) {
#ifdef _WIN32
	_putenv_s(name, value.c_str()); // an empty value takes it out
#else
	if (value.empty()) {
		unsetenv(name);
	} else {
		setenv(name, value.c_str(), 1);
	}
#endif
}

void WriteHost(const fs::path& path, std::string_view text) {
	fs::create_directories(path.parent_path());
	std::ofstream(path, std::ios::binary) << text;
}

std::string ReadHost(const fs::path& path) {
	std::ifstream file(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(file), {}};
}

// Every file and folder below a folder, with what is in the files.
std::map<std::string, std::string> Snapshot(const fs::path& folder) {
	std::map<std::string, std::string> all;
	for (const auto& entry: fs::recursive_directory_iterator(folder)) {
		all[Common::PathToGenericString(entry.path().lexically_relative(folder))] =
		    entry.is_directory() ? "<folder>" : ReadHost(entry.path());
	}
	return all;
}

// What run() prints to stdout: the log that a player has.
std::string Printed(const fs::path& scratch, const std::function<void()>& run) {
	const auto file = scratch / "stdout.txt";
	std::fflush(stdout);
#ifdef _WIN32
	const int keep = _dup(1);
	FILE*     out  = _wfopen(file.c_str(), L"wb");
	_dup2(_fileno(out), 1);
#else
	const int keep = dup(1);
	FILE*     out  = std::fopen(file.c_str(), "wb");
	dup2(fileno(out), 1);
#endif
	std::fclose(out);
	run();
	std::fflush(stdout);
#ifdef _WIN32
	_dup2(keep, 1);
	_close(keep);
#else
	dup2(keep, 1);
	close(keep);
#endif
	auto text = ReadHost(file);
	std::erase(text, '\r');
	return text;
}

size_t Count(std::string_view text, std::string_view part) {
	size_t count = 0;
	for (auto at = text.find(part); at != std::string_view::npos; at = text.find(part, at + part.size())) {
		count++;
	}
	return count;
}

// The content of a guest file, or "error <code>".
std::string ReadGuest(const std::string& path) {
	const int fd = FileSystem::KernelOpen(path.c_str(), ReadOnly, 0);
	if (fd < 0) {
		return "error " + std::to_string(fd);
	}
	std::string text(256, '\0');
	const auto  bytes = FileSystem::KernelRead(fd, text.data(), text.size());
	FileSystem::KernelClose(fd);
	text.resize(bytes > 0 ? static_cast<size_t>(bytes) : 0);
	return text;
}

int64_t GuestSize(const std::string& path) {
	FileSystem::FileStat stat {};
	const int            result = FileSystem::KernelStat(path.c_str(), &stat);
	return result == OK ? stat.st_size : result;
}

bool GuestIsFolder(const std::string& path) {
	FileSystem::FileStat stat {};
	return FileSystem::KernelStat(path.c_str(), &stat) == OK && (stat.st_mode & 0040000u) != 0;
}

// Name and type ("name" or "name/") of a guest folder's entries, in the order the game gets them.
std::vector<std::string> List(const std::string& path) {
	std::vector<std::string> names;
	const int                fd = FileSystem::KernelOpen(path.c_str(), Directory, 0);
	if (fd < 0) {
		return {"error " + std::to_string(fd)};
	}
	std::array<char, 512> block {};
	for (int size = 0; (size = FileSystem::KernelGetdents(fd, block.data(), block.size())) > 0;) {
		for (int at = 0; at < size;) {
			uint16_t length = 0;
			std::memcpy(&length, block.data() + at + 4, sizeof(length));
			std::string name(block.data() + at + 8, static_cast<uint8_t>(block[at + 7]));
			if (name != "." && name != "..") {
				names.push_back(name + (block[at + 6] == 4 ? "/" : ""));
			}
			at += length;
		}
	}
	FileSystem::KernelClose(fd);
	return names;
}

std::string Sorted(std::vector<std::string> names) {
	std::sort(names.begin(), names.end());
	std::string text;
	for (const auto& name: names) {
		text += (text.empty() ? "" : " ") + name;
	}
	return text;
}

// A new game folder, mods folder and folder for the game's own data for each case.
struct Fixture {
	fs::path root, game, mods, data;
	bool     default_place = false; // "mods" where the engine runs, no KYTY_MODS_DIR

	explicit Fixture(const char* name, const char* climb = "") {
		g_case = name;
		static int number = 0;
		root = fs::canonical(fs::temp_directory_path()) /
		       ("kyty_game_folder_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" +
		        std::to_string(number++));
		game = root / "game";
		mods = root / "mods";
		data = root / "data";
		WriteHost(game / "eboot.bin", "EBOOT");
		WriteHost(game / "assets/a.bin", "game a");
		WriteHost(game / "assets/b.bin", "game bb");
		WriteHost(game / "assets/deep/c.bin", "game c");
		WriteHost(game / "Mixed/Case.TXT", "game case");
		fs::create_directories(game / "empty");
		fs::create_directories(data);
		SetSwitch("KYTY_GAME_READONLY", "");
		SetSwitch("KYTY_MODS", "");
		SetSwitch("KYTY_PATH_CLIMB", climb);
		SetSwitch("KYTY_MODS_CODE", "");
		SetSwitch("KYTY_MODS_DIR", fs::exists(mods) ? Common::PathToString(mods) : "");
		FileSystem::Initialize();
		FileSystem::Mount(data, "/download0");
	}
	~Fixture() {
		FileSystem::Shutdown();
		std::error_code error;
		fs::remove_all(root, error);
	}
	std::string Mount() {
		if (const char* set = std::getenv("KYTY_MODS_DIR"); fs::exists(mods) && (set == nullptr || set[0] == '\0') && !default_place) {
			SetSwitch("KYTY_MODS_DIR", Common::PathToString(mods));
		}
		return Printed(root, [&] { FileSystem::MountGameFolder(game); });
	}
};

std::string Name(const char* what, const std::string& path) {
	return std::string(what) + " " + path;
}

int Close(int fd) {
	return fd >= 0 ? FileSystem::KernelClose(fd) : fd;
}

void ReadOnlyCase(bool climb) {
	Fixture    f(climb ? "read-only, KYTY_PATH_CLIMB=1" : "read-only", climb ? "1" : "");
	const int  climbed = climb ? KERNEL_ERROR_EROFS : KERNEL_ERROR_ENOENT; // a path out of its mount point is not even found
	const auto before = Snapshot(f.game);
	f.Mount();
	WriteHost(f.data / "mine.bin", "mine");
	const auto log = Printed(f.root, [&] {
		for (const std::string point: {"/app0", "/hostapp"}) {
			for (const int flags: {WriteOnly, ReadWrite, ReadWrite | Append, WriteOnly | Creat, WriteOnly | Creat | Trunc,
			                       ReadWrite | Trunc, ReadOnly | Trunc}) {
				Check(FileSystem::KernelOpen((point + "/assets/a.bin").c_str(), flags, 0777) == KERNEL_ERROR_EROFS,
				      Name("a file cannot be opened to change it", point) + " flags " + std::to_string(flags));
			}
			for (const int flags: {WriteOnly | Creat, ReadWrite | Creat | Trunc, ReadOnly | Creat, WriteOnly | Creat | Excl}) {
				Check(FileSystem::KernelOpen((point + "/assets/new.bin").c_str(), flags, 0777) == KERNEL_ERROR_EROFS,
				      Name("no new file", point));
				Check(FileSystem::KernelOpen((point + "/other/new.bin").c_str(), flags, 0777) == KERNEL_ERROR_EROFS,
				      Name("no new file in a new folder", point));
			}
			Check(FileSystem::KernelUnlink((point + "/assets/a.bin").c_str()) == KERNEL_ERROR_EROFS, Name("no unlink", point));
			Check(FileSystem::KernelRename((point + "/assets/a.bin").c_str(), (point + "/assets/z.bin").c_str()) ==
			          KERNEL_ERROR_EROFS,
			      Name("no rename", point));
			Check(FileSystem::KernelRename((point + "/assets/a.bin").c_str(), "/download0/a.bin") == KERNEL_ERROR_EROFS,
			      Name("no rename out of it", point));
			Check(FileSystem::KernelRename("/download0/mine.bin", (point + "/assets/b.bin").c_str()) == KERNEL_ERROR_EROFS,
			      Name("no rename into it", point));
			Check(FileSystem::KernelMkdir((point + "/new").c_str(), 0777) == KERNEL_ERROR_EROFS, Name("no mkdir", point));
			Check(FileSystem::KernelRmdir((point + "/empty").c_str()) == KERNEL_ERROR_EROFS, Name("no rmdir", point));
		}
		// Other spellings of the same places, also from the game's other folders.
		for (const char* path: {"/app0//assets/a.bin", "/app0/./assets/a.bin", "\\app0\\assets\\a.bin", "/app0/assets/../assets/a.bin",
		                        "/app0/../game/assets/a.bin", "/download0/../game/assets/a.bin"}) {
			const int want = Count(path, "../game") != 0 ? climbed : KERNEL_ERROR_EROFS;
			Check(FileSystem::KernelOpen(path, WriteOnly | Creat | Trunc, 0777) == want, Name("no write to", path));
			Check(FileSystem::KernelUnlink(path) == want, Name("no unlink of", path));
		}
		Check(FileSystem::KernelMkdir("/download0/../game/new", 0777) == climbed, "no mkdir from /download0");
		Check(FileSystem::KernelRmdir("/download0/../game/empty") == climbed, "no rmdir from /download0");
		Check(FileSystem::KernelRename("/download0/mine.bin", "/download0/../game/mine.bin") == climbed,
		      "no rename from /download0");
	});
	Check(Snapshot(f.game) == before, "the game folder is as it was");
	Check(ReadHost(f.data / "mine.bin") == "mine", "the file that could not be moved is still there");

	// The first few are named, one line each, without this PC's folders.
	Check(Count(log, "game-folder: ") >= 3 && Count(log, "game-folder: ") <= 12, "the first few refusals are in the log:\n" + log);
	Check(Count(log, "assets/a.bin") >= 1, "the log names the file");
	Check(Count(log, Common::PathToGenericString(f.root)) == 0 && Count(log, Common::PathToString(f.root)) == 0,
	      "the log has no folder of this PC");
}

void TestReadOnly() {
	ReadOnlyCase(false);
	ReadOnlyCase(true);
}

void TestReadOnlyStillReads() {
	Fixture f("read-only, reading");
	f.Mount();
	const auto log = Printed(f.root, [&] {
		Check(ReadGuest("/app0/assets/a.bin") == "game a" && ReadGuest("/hostapp/assets/a.bin") == "game a", "files are read");
		Check(FileSystem::KernelOpen("/app0/none.bin", ReadOnly, 0) == KERNEL_ERROR_ENOENT &&
		          FileSystem::KernelOpen("/app0/none.bin", WriteOnly, 0) == KERNEL_ERROR_ENOENT,
		      "a file that is not there is not found");
		Check(FileSystem::KernelOpen("/app0/assets/a.bin", WriteOnly | Creat | Excl, 0777) == KERNEL_ERROR_EEXIST,
		      "a file that is there exists already");
		Check(FileSystem::KernelMkdir("/app0/assets", 0777) == KERNEL_ERROR_EEXIST, "a folder that is there exists already");
		Check(FileSystem::KernelOpen("/app0/assets", WriteOnly, 0) == KERNEL_ERROR_EISDIR, "a folder is not opened to write");
		const int fd = FileSystem::KernelOpen("/app0/assets/a.bin", ReadOnly | Creat, 0777);
		Check(fd >= 3, "a file that is there opens for reading with O_CREAT");
		Check(FileSystem::KernelWrite(fd, "x", 1) == KERNEL_ERROR_EBADF && FileSystem::KernelPwrite(fd, "x", 1, 0) == KERNEL_ERROR_EBADF &&
		          FileSystem::KernelFtruncate(fd, 0) == KERNEL_ERROR_EBADF,
		      "nothing is written through it");
		Close(fd);
	});
	Check(log.empty(), "reading writes nothing into the log: " + log);
	Check(ReadHost(f.game / "assets/a.bin") == "game a", "the file is as it was");
}

void WriteCycle(const std::string& point) {
	const auto file = point + "/save.bin", moved = point + "/save2.bin", folder = point + "/folder";
	int        fd = FileSystem::KernelOpen(file.c_str(), WriteOnly | Creat | Trunc, 0777);
	Check(fd >= 3 && FileSystem::KernelWrite(fd, "saved", 5) == 5 && FileSystem::KernelPwrite(fd, "S", 1, 0) == 1 &&
	          FileSystem::KernelFtruncate(fd, 4) == OK && Close(fd) == OK,
	      Name("create and write", point));
	Check(ReadGuest(file) == "Save", Name("read back", point));
	Check(FileSystem::KernelRename(file.c_str(), moved.c_str()) == OK && ReadGuest(moved) == "Save", Name("rename", point));
	Check(FileSystem::KernelMkdir(folder.c_str(), 0777) == OK && FileSystem::KernelRmdir(folder.c_str()) == OK,
	      Name("mkdir and rmdir", point));
	Check(FileSystem::KernelUnlink(moved.c_str()) == OK && ReadGuest(moved) == "error " + std::to_string(KERNEL_ERROR_ENOENT),
	      Name("unlink", point));
}

void TestOwnWrites() {
	Fixture f("our own writes");
	f.Mount();
	// The engine's folders beside the game's, and in it: a player may have put the engine into the game folder.
	fs::create_directories(f.game / "_SaveData/1");
	FileSystem::Mount(f.game / "_SaveData/1", "/savedata0");
	const auto log = Printed(f.root, [&] {
		WriteCycle("/download0");
		WriteCycle("/savedata0");
	});
	Check(log.empty(), "nothing was refused: " + log);
	// The engine's own code (shader cache, logs) does not go through the game's calls.
	Common::File::CreateDirectories(f.game / "_PipelineCache");
	Common::File file;
	Check(file.Create(f.game / "_PipelineCache/x.bin"), "the engine's own files are created");
	file.Write("x", 1);
	file.Close();
	Check(ReadHost(f.game / "_PipelineCache/x.bin") == "x", "the engine's own files are written");
}

void TestReadOnlyOff() {
	Fixture f("KYTY_GAME_READONLY=0");
	SetSwitch("KYTY_GAME_READONLY", "0");
	f.Mount();
	WriteCycle("/app0");
	WriteCycle("/hostapp");
	const int fd = FileSystem::KernelOpen("/app0/other/new.bin", WriteOnly | Creat, 0777);
	Check(fd >= 3 && Close(fd) == OK && fs::exists(f.game / "other/new.bin"), "new files as before");
	SetSwitch("KYTY_GAME_READONLY", "1");
	f.Mount();
	Check(FileSystem::KernelUnlink("/app0/other/new.bin") == KERNEL_ERROR_EROFS, "KYTY_GAME_READONLY=1 is the default");
}

void AddMods(const Fixture& f);

// Program code of a mod is not used: by its name, by its first bytes, and at the places that load code whatever the
// mods folder has by then.
void TestCode() {
	Fixture f("program code");
	WriteHost(f.game / "sce_module/libc.prx", "game libc");
	WriteHost(f.mods / "eboot.bin", "mod code");
	WriteHost(f.mods / "sce_module/LIBC.PRX", "mod code");
	WriteHost(f.mods / "assets/x.sprx", "mod code");
	WriteHost(f.mods / "assets/x.self", "mod code");
	WriteHost(f.mods / "assets/x.elf", "mod code");
	WriteHost(f.mods / "assets/plugin.bin", "\x7f""ELF code");
	WriteHost(f.mods / "assets/ps4.dat", "\x4f\x15\x3d\x1d code");
	WriteHost(f.mods / "assets/ps5.dat", "\x54\x14\xf5\xee code");
	WriteHost(f.mods / "assets/a.bin", "ELF is only a word here");
	WriteHost(f.mods / "assets/short.bin", "\x7f""EL");
	WriteHost(f.mods / "my_eboot.bin.txt", "text");
	auto log = f.Mount();
	Check(Count(log, "3 files") == 1 && Count(log, "program code") == 8 && Count(log, "\n") == 12, "each is named, on one line:\n" + log);
	for (const char* name: {"left out: eboot.bin", "LIBC.PRX", "x.sprx", "x.self", "x.elf", "plugin.bin", "ps4.dat", "ps5.dat"}) {
		Check(Count(log, name) == 1, Name("the log names", name));
	}
	const auto none = "error " + std::to_string(KERNEL_ERROR_ENOENT);
	Check(ReadGuest("/app0/eboot.bin") == "EBOOT" && ReadGuest("/app0/sce_module/libc.prx") == "game libc" &&
	          ReadGuest("/app0/assets/plugin.bin") == none && ReadGuest("/app0/assets/ps5.dat") == none && ReadGuest("/app0/assets/x.elf") == none,
	      "the game does not get them");
	Check(ReadGuest("/app0/assets/a.bin") == "ELF is only a word here" && ReadGuest("/app0/assets/short.bin").size() == 3, "other files work");
	Check(Sorted(List("/app0/assets")) == "a.bin b.bin deep/ short.bin", "nor are they listed: " + Sorted(List("/app0/assets")));

	// Swapped after the start: reading it gives the new bytes, running it does not.
	WriteHost(f.mods / "assets/a.bin", "\x7f""ELF swapped");
	for (const std::string point: {"/app0", "/hostapp"}) {
		Check(FileSystem::GetRealFilename(point + "/assets/a.bin") == f.mods / "assets/a.bin", "data comes from the mod");
		Check(FileSystem::GetRealCodeFilename(point + "/assets/a.bin") == f.game / "assets/a.bin" &&
		          FileSystem::GetRealCodeFilename(point + "/eboot.bin") == f.game / "eboot.bin" &&
		          !fs::exists(FileSystem::GetRealCodeFilename(point + "/assets/short.bin")),
		      "code comes from the game or not at all");
	}

	for (const char* no: {"0", "yes", "2", " 1"}) {
		SetSwitch("KYTY_MODS_CODE", no);
		f.Mount();
		Check(FileSystem::GetRealCodeFilename("/app0/eboot.bin") == f.game / "eboot.bin", "only KYTY_MODS_CODE=1 allows it");
	}
	SetSwitch("KYTY_MODS_CODE", "1");
	log = f.Mount();
	Check(FileSystem::GetRealCodeFilename("/app0/eboot.bin") == f.mods / "eboot.bin" && ReadGuest("/app0/eboot.bin") == "mod code",
	      "KYTY_MODS_CODE=1 allows it");
	Check(Count(log, "KYTY_MODS_CODE=1") == 1 && Count(log, "program code") == 1 && Count(log, "9 files\n") == 1, "and one line says so:\n" + log);

	SetSwitch("KYTY_MODS_CODE", "");
	fs::remove_all(f.mods);
	for (int i = 0; i < 23; i++) {
		WriteHost(f.mods / ("p" + std::to_string(i) + ".prx"), "x");
	}
	log = f.Mount();
	Check(Count(log, ".prx") == 20 && Count(log, "3 more") == 1, "the first 20 are named:\n" + log);
	Check(FileSystem::GetRealFilename("/app0/eboot.bin") == f.game / "eboot.bin", "with nothing else in it the folder is not used");

	// Every source file that loads a program asks for the game's own file.
	const char* source = std::getenv("KYTY_TEST_SOURCE");
	if (source == nullptr) {
		std::printf("GameFolderTests: no KYTY_TEST_SOURCE, the engine's source is not looked at\n");
		return;
	}
	int loaders = 0;
	for (const auto& entry: fs::recursive_directory_iterator(source)) {
		const auto name = Common::PathToGenericString(entry.path().filename());
		if (entry.is_directory() || !name.ends_with(".cpp") || name == "fileSystem.cpp") {
			continue;
		}
		const auto text = ReadHost(entry.path());
		if (Count(text, "LoadProgram(") != 0 || name == "loadExec.cpp") {
			loaders++;
			Check(Count(text, "GetRealFilename(") == 0, Name("code is loaded with GetRealCodeFilename in", name));
		}
	}
	Check(loaders == 5, "the places that load code: " + std::to_string(loaders));
}

void TestLimits() {
	Fixture f("limits");
	AddMods(f);
	const auto load = [&](size_t limit) {
		std::shared_ptr<const FileSystem::ModsFolder> mods;
		const auto text = Printed(f.root, [&] {
			mods = FileSystem::ModsFolder::Load(f.mods, f.game, [&](const std::string& name) { return f.game / name; }, false, limit);
		});
		return std::pair {mods, text};
	};
	const auto entries = Snapshot(f.mods).size(); // files and folders
	Check(load(entries).first != nullptr, "as many entries as may be");
	const auto [mods, text] = load(entries - 1);
	Check(mods == nullptr && Count(text, "\n") == 1 && Count(text, "too many") == 1, "one more, and the folder is not used: " + text);

	WriteHost(f.mods / "assets/A.BIN", "large letters");
	const auto log = f.Mount();
	if (ReadHost(f.mods / "assets/a.bin") == "large letters") {
		std::printf("GameFolderTests: large and small letters are one name on this PC, that part is left out\n");
		return;
	}
	Check(ReadGuest("/app0/assets/a.bin") == "large letters" && ReadGuest("/app0/assets/A.BIN") == "large letters", "the first of two such names");
	Check(Count(log, "4 files") == 1 && Count(log, "left out: assets/a.bin") == 1, "the other is named:\n" + log);
	Check(Sorted(List("/app0/assets")) == "a.bin b.bin deep/ new.bin", "one name in the folder: " + Sorted(List("/app0/assets")));
}

// A path that goes up and out of the place it is mounted at finds nothing, whatever the call.
void TestClimb() {
	Fixture f("paths out of their mount point");
	WriteHost(f.root / "outside/save.txt", "somebody's own file");
	WriteHost(f.data / "mine.bin", "mine");
	WriteHost(f.data / "sub/deep.bin", "deep");
	fs::create_directories(f.root / "save");
	FileSystem::Mount(f.root / "save", "/savedata0");
	f.Mount();
	const auto        outside = Snapshot(f.root / "outside");
	const std::string none    = "error " + std::to_string(KERNEL_ERROR_ENOENT);
	uint32_t          ids[1] {};
	uint64_t          sizes[1] {};
	Loader::SymbolDatabase symbols;
	Libs::LibKernelApr::InitLibKernel_1_Apr(&symbols);
	const auto* apr = symbols.FindByNid("w5fcCG+t31g", Loader::SymbolType::Func);
	using Resolve   = int(KYTY_SYSV_ABI*)(const char*, const char* const*, uint32_t, uint32_t*, uint64_t*, uint32_t*);

	const auto log = Printed(f.root, [&] {
		for (const std::string point: {"/app0", "/hostapp", "/download0", "/savedata0"}) {
			for (const char* up: {"/../", "/./../", "//..//", "\\..\\", "/sub/../../", "/sub/deeper/../../../", "/../data/../"}) {
				const auto file = point + up + "outside/save.txt", fresh = point + up + "outside/new.txt", dir = point + up + "outside";
				Check(ReadGuest(file) == none, Name("no read of", file));
				Check(GuestSize(file) == KERNEL_ERROR_ENOENT && FileSystem::KernelCheckReachability(file.c_str()) == KERNEL_ERROR_ENOENT &&
				          FileSystem::GetRealFilename(file).empty() && FileSystem::GetRealCodeFilename(file).empty(),
				      Name("it is not there:", file));
				Check(FileSystem::KernelOpen(dir.c_str(), Directory, 0) == KERNEL_ERROR_ENOENT, Name("no listing of", dir));
				for (const int flags: {WriteOnly, ReadWrite | Creat, WriteOnly | Creat | Trunc}) {
					Check(FileSystem::KernelOpen(file.c_str(), flags, 0777) == KERNEL_ERROR_ENOENT &&
					          FileSystem::KernelOpen(fresh.c_str(), flags, 0777) == KERNEL_ERROR_ENOENT,
					      Name("no write to", file));
				}
				Check(FileSystem::KernelUnlink(file.c_str()) == KERNEL_ERROR_ENOENT && FileSystem::KernelRmdir(dir.c_str()) == KERNEL_ERROR_ENOENT &&
				          FileSystem::KernelMkdir((dir + "/new").c_str(), 0777) == KERNEL_ERROR_ENOENT &&
				          FileSystem::KernelRename("/download0/mine.bin", fresh.c_str()) == KERNEL_ERROR_ENOENT &&
				          FileSystem::KernelRename(file.c_str(), "/download0/got.txt") == KERNEL_ERROR_ENOENT,
				      Name("nothing is made, moved or removed at", dir));
				const char* const paths[] = {file.c_str()};
				uint32_t          index   = 0;
				Check(reinterpret_cast<Resolve>(apr->vaddr)("", paths, 1, ids, sizes, &index) != OK, Name("no streaming of", file));
			}
			// Windows takes dots and spaces off the end of some names.
			for (const char* up: {"/.. /", "/.../", "/.. ", "/sub/.. /.. /"}) {
				Check(FileSystem::GetRealFilename(point + up).empty(), Name("not a name:", point + up));
			}
		}
#ifdef _WIN32
		const auto whole = Common::PathToGenericString(f.root / "outside/save.txt");
		Check(ReadGuest("/download0/" + whole) == none && FileSystem::KernelOpen(("/download0/" + whole).c_str(), WriteOnly | Trunc, 0) < 0 &&
		          FileSystem::GetRealFilename("/download0/" + whole).empty() && FileSystem::GetRealFilename("/download0/C:x").empty(),
		      "a drive in the path");
#endif
	});
	Check(Snapshot(f.root / "outside") == outside && ReadHost(f.data / "mine.bin") == "mine", "the files outside are as they were");
	Check(Count(log, "file-path: ") == 8 && Count(log, "\n") == 8, "the first few are in the log:\n" + log);
	Check(Count(Printed(f.root, [] { FileSystem::PrintGameFolderSummary(); }), "\n") == 1, "and all are counted at the end");

	// Up and still inside is the same as without it, and so is a name that only has dots in it.
	const auto quiet = Printed(f.root, [&] {
		for (const char* path: {"/download0/sub/../mine.bin", "/download0/none/../mine.bin", "/download0/./sub/./../mine.bin",
		                        "/download0/sub/deep.bin/../../mine.bin", "\\download0\\sub\\..\\mine.bin"}) {
			Check(ReadGuest(path) == "mine", Name("inside:", path));
		}
		Check(FileSystem::GetRealFilename("/download0/sub/../Mine2.bin") == f.data / "Mine2.bin", "letters stay as they are");
		Check(GuestIsFolder("/download0/sub/..") && GuestIsFolder("/download0/sub/../") && GuestIsFolder("/download0/sub/../sub/"), "folders");
		Check(ReadGuest("/download0/sub/../mine.bin/") == ReadGuest("/download0/mine.bin/"), "a '/' behind a file's name is kept");
		Check(FileSystem::GetRealFilename("/download0/none/../sub/") == f.data / "sub/", "and one behind a folder's");
		int fd = FileSystem::KernelOpen("/savedata0/x/../new.bin", WriteOnly | Creat, 0777);
		Check(fd >= 3 && Close(fd) == OK && fs::exists(f.root / "save/new.bin") && !fs::exists(f.root / "save/x"), "a new file");
		fd = FileSystem::KernelOpen("/savedata0/..a..b..", WriteOnly | Creat, 0777);
		Check(fd >= 3 && Close(fd) == OK, "a name with dots");
	});
	Check(quiet.empty(), "none of it is in the log: " + quiet);
}

void TestClimbOn() {
	Fixture f("KYTY_PATH_CLIMB=1", "1");
	WriteHost(f.root / "outside/save.txt", "outside");
	fs::create_directories(f.data / "sub");
	Check(Count(f.Mount(), "KYTY_PATH_CLIMB=1") == 1, "the log says it");
	Check(ReadGuest("/download0/../outside/save.txt") == "outside" && ReadGuest("/app0/../outside/save.txt") == "outside", "reads as before");
	Check(FileSystem::GetRealFilename("/download0/sub/../x") == f.data / "sub/../x", "the path is not touched");
	const int fd = FileSystem::KernelOpen("/download0/../outside/new.txt", WriteOnly | Creat, 0777);
	Check(fd >= 3 && Close(fd) == OK && fs::exists(f.root / "outside/new.txt"), "writes as before");
}

// Only when asked for by name: how long the start takes with many files in one folder, and with many folders.
void Timing() {
	for (const int count: {1000, 10000, 30000}) {
		for (const bool folders: {false, true}) {
			Fixture f("timing");
			for (int i = 0; i < count; i++) {
				WriteHost(f.mods / "assets" / (folders ? std::to_string(i) + "/x.dat" : std::to_string(i) + ".dat"), "x");
			}
			const auto start = std::chrono::steady_clock::now();
			f.Mount();
			const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
			std::printf("%d %s: %lld ms\n", count, folders ? "folders with one file" : "files in one folder", static_cast<long long>(ms));
			std::fflush(stdout);
		}
	}
}

void AddMods(const Fixture& f) {
	WriteHost(f.mods / "assets/a.bin", "the mod's a");
	WriteHost(f.mods / "assets/new.bin", "the mod's new");
	WriteHost(f.mods / "mixed/case.txt", "the mod's case");
	WriteHost(f.mods / "extra/more/only.bin", "the mod's only");
}

void TestOverlay() {
	Fixture f("mods");
	AddMods(f);
	const auto game = Snapshot(f.game), mods = Snapshot(f.mods);
	const auto log = f.Mount();
	for (const std::string point: {"/app0", "/hostapp"}) {
		Check(ReadGuest(point + "/assets/a.bin") == "the mod's a", Name("a file of the mod", point));
		Check(ReadGuest(point + "/assets/new.bin") == "the mod's new", Name("a new file of the mod", point));
		Check(ReadGuest(point + "/extra/more/only.bin") == "the mod's only", Name("a file in a new folder", point));
		Check(ReadGuest(point + "/assets/b.bin") == "game bb" && ReadGuest(point + "/assets/deep/c.bin") == "game c" &&
		          ReadGuest(point + "/eboot.bin") == "EBOOT",
		      Name("everything else is the game's", point));
		Check(ReadGuest(point + "/assets/none.bin") == "error " + std::to_string(KERNEL_ERROR_ENOENT), Name("neither has it", point));
	}
	for (const char* path: {"/app0/ASSETS/A.bin", "/app0//assets///a.bin", "/app0/./assets/./a.bin", "/app0/assets/deep/../a.bin",
	                        "\\app0\\assets\\a.bin", "/app0/none/../assets/a.bin"}) {
		Check(ReadGuest(path) == "the mod's a", Name("the same file spelled", path));
	}
	Check(ReadGuest("/app0/Mixed/Case.TXT") == "the mod's case", "large and small letters do not matter");
	Check(GuestSize("/app0/assets/a.bin") == 11 && GuestSize("/app0/assets/b.bin") == 7, "stat has the size of the file that is opened");
	Check(FileSystem::KernelCheckReachability("/app0/extra/more/only.bin") == OK &&
	          FileSystem::KernelCheckReachability("/app0/extra") == OK &&
	          FileSystem::KernelCheckReachability("/app0/extra/none") == KERNEL_ERROR_ENOENT,
	      "reachability agrees");
	const int            fd = FileSystem::KernelOpen("/app0/assets/a.bin", ReadOnly, 0);
	FileSystem::FileStat stat {};
	char                 part[4] {};
	Check(fd >= 3 && FileSystem::KernelFstat(fd, &stat) == OK && stat.st_size == 11 && FileSystem::KernelPread(fd, part, 3, 4) == 3 &&
	          std::string_view(part) == "mod",
	      "fstat and pread are the mod's");
	Close(fd);
	Check(FileSystem::GetRealFilename("/app0/assets/a.bin") == f.mods / "assets/a.bin" &&
	          FileSystem::GetRealFilename("/app0/assets/b.bin") == f.game / "assets/b.bin" &&
	          FileSystem::GetRealFilename("/app0") == f.game / "" && FileSystem::GetRealFilename("/app0/assets") == f.game / "assets",
	      "the engine's own look-ups agree");

	// Folders: what the game has, then what only the mod has; every name once.
	Check(Sorted(List("/app0/assets")) == "a.bin b.bin deep/ new.bin", "a folder that both have: " + Sorted(List("/app0/assets")));
	Check(Sorted(List("/app0/")) == "Mixed/ assets/ eboot.bin empty/ extra/", "the first folder: " + Sorted(List("/app0/")));
	Check(Sorted(List("/app0/extra")) == "more/" && Sorted(List("/app0/extra/more/")) == "only.bin", "a folder of the mod only");
	Check(Sorted(List("/app0/Mixed")) == "Case.TXT", "one spelling only: the game's");
	Check(Sorted(List("/app0/assets/deep")) == "c.bin", "a folder of the game only");
	Check(GuestIsFolder("/app0/extra") && GuestIsFolder("/app0/assets/") && !GuestIsFolder("/app0/assets/a.bin"), "stat of folders");
	const int dir = FileSystem::KernelOpen("/app0/assets", Directory, 0);
	Check(dir >= 3 && FileSystem::KernelFstat(dir, &stat) == OK && stat.st_size == GuestSize("/app0/assets"),
	      "stat and the open folder have one size");
	Close(dir);

	// The files of the mods folder are not changed either, whatever the switch for the game folder says.
	for (const char* off: {"", "0"}) {
		SetSwitch("KYTY_GAME_READONLY", off);
		f.Mount();
		Printed(f.root, [&] {
			for (const int flags: {WriteOnly, ReadWrite, WriteOnly | Creat | Trunc, ReadOnly | Trunc}) {
				Check(FileSystem::KernelOpen("/app0/assets/a.bin", flags, 0777) == KERNEL_ERROR_EROFS, "a mod's file is not changed");
			}
			Check(FileSystem::KernelUnlink("/app0/assets/new.bin") == KERNEL_ERROR_EROFS &&
			          FileSystem::KernelRename("/app0/assets/new.bin", "/download0/x") == KERNEL_ERROR_EROFS &&
			          FileSystem::KernelRename("/app0/assets/b.bin", "/app0/assets/a.bin") == KERNEL_ERROR_EROFS &&
			          FileSystem::KernelRmdir("/app0/extra/more") == KERNEL_ERROR_EROFS &&
			          FileSystem::KernelUnlink("/download0/../mods/assets/a.bin") == KERNEL_ERROR_ENOENT &&
			          FileSystem::KernelUnlink("/app0/../mods/assets/a.bin") == KERNEL_ERROR_ENOENT,
			      "a mod's file is not moved or removed");
		});
	}
	Check(Snapshot(f.mods) == mods && Snapshot(f.game) == game, "both folders are as they were");

	Check(Count(log, "4 files") == 1 && Count(log, "assets/a.bin") == 1 && Count(log, "extra/more/only.bin") == 1,
	      "the log says how many and which:\n" + log);
	Check(Count(log, Common::PathToGenericString(f.root)) == 0 && Count(log, Common::PathToString(f.root)) == 0,
	      "the log has no folder of this PC");
}

void TestEscapes() {
	Fixture f("escapes");
	AddMods(f);
	WriteHost(f.root / "secret.bin", "secret");
	WriteHost(f.root / "outside/secret.bin", "secret");
	std::error_code error;
	fs::create_symlink(f.root / "secret.bin", f.mods / "assets/b.bin", error);
	const bool links = !error; // Windows lets only some users make links
	if (links) {
		fs::create_directory_symlink(f.root / "outside", f.mods / "linked", error);
		fs::create_symlink(f.root / "nowhere", f.mods / "assets/broken.bin", error);
		fs::create_directory_symlink(f.mods, f.mods / "extra/loop", error);
		fs::create_symlink("a.bin", f.mods / "assets/inside.bin", error);
	} else {
		std::printf("GameFolderTests: no links on this PC, that part is left out\n");
	}
	WriteHost(f.root / "outside/hard.bin", "hard");
	fs::create_hard_link(f.root / "outside/hard.bin", f.mods / "extra/hard.bin", error);
	const bool hard = !error;
#ifdef _WIN32
	const auto quoted = [](const fs::path& path) { return "\"" + path.string() + "\""; };
	Check(std::system(("mklink /J " + quoted(f.mods / "junction") + " " + quoted(f.root / "outside") + " >nul").c_str()) == 0, "make a junction");
#endif
	const auto log = f.Mount();
	Check(hard && ReadGuest("/app0/extra/hard.bin") == "hard", "a hard link is a file like any other:\n" + log);
#ifdef _WIN32
	Check(ReadGuest("/app0/junction/secret.bin").starts_with("error") && Count(log, "left out: junction") == 1, "a junction is not followed:\n" + log);
#endif
	const auto none = "error " + std::to_string(KERNEL_ERROR_ENOENT);
	if (links) {
		Check(ReadGuest("/app0/assets/b.bin") == "game bb", "a link out of the mods folder is not followed");
		Check(ReadGuest("/app0/linked/secret.bin") == none && ReadGuest("/app0/assets/broken.bin") == none, "nor one of a folder");
		Check(ReadGuest("/app0/extra/loop/assets/a.bin") == none, "nor a circle");
		Check(ReadGuest("/app0/assets/inside.bin") == "the mod's a", "a link to a file in the mods folder is that file");
		Check(Sorted(List("/app0/assets")) == "a.bin b.bin deep/ inside.bin new.bin", "links left out are not listed");
		Check(Count(log, "assets/b.bin") == 1 && Count(log, "linked") == 1, "the log names the links left out:\n" + log);
		Check(Count(log, "secret") == 0 && Count(log, "outside/") == 0, "and not where they go");
	}
	// Up and out again never finds a mod's file, and what the game folder says to it is what it said before.
	std::vector<std::string> with, without;
	const char* const paths[] = {"/app0/../mods/assets/new.bin", "/app0/../assets/new.bin", "/app0/assets/../../assets/new.bin",
	                             "/app0/C:/assets/new.bin", "/app0/assets/new.bin/", "/app0/assets/new.bin/.", "/app0/../secret.bin",
	                             "/app0/..", "/app0/assets/new.bin:x"};
	for (const char* path: paths) {
		with.push_back(ReadGuest(path));
	}
	const auto real = f.root / "secret.bin";
	Check(ReadGuest("/app0/" + Common::PathToGenericString(real)) != "the mod's new", "a whole path");
	SetSwitch("KYTY_MODS", "0");
	f.Mount();
	for (const char* path: paths) {
		without.push_back(ReadGuest(path));
	}
	Check(with == without, "a path out of the folder is what it was without mods");
}

void TestConflicts() {
	Fixture f("file against folder");
	WriteHost(f.mods / "assets", "a file where the game has a folder");
	WriteHost(f.mods / "eboot.bin/x.bin", "a folder where the game has a file");
	WriteHost(f.mods / "ok.bin", "ok");
	const auto log = f.Mount();
	Check(ReadGuest("/app0/assets/a.bin") == "game a" && GuestIsFolder("/app0/assets"), "the game's folder stays a folder");
	Check(ReadGuest("/app0/eboot.bin") == "EBOOT", "the game's file stays a file");
	Check(Sorted(List("/app0")) == "Mixed/ assets/ eboot.bin empty/ ok.bin", "nothing is listed twice: " + Sorted(List("/app0")));
	Check(ReadGuest("/app0/eboot.bin/x.bin").starts_with("error"), "nothing is below a file");
	Check(ReadGuest("/app0/ok.bin") == "ok", "the rest works");
	Check(Count(log, "1 file ") == 1 && Count(log, "assets") == 1 && Count(log, "eboot.bin") == 1, "the log names both:\n" + log);

	g_case = "the mods folder is the game folder";
	const auto before = Snapshot(f.game);
	for (const auto& folder: {f.game, f.root}) {
		SetSwitch("KYTY_MODS_DIR", Common::PathToString(folder));
		const auto text = f.Mount();
		Check(Count(text, "mods:") == 1, "one line says that it is off: " + text);
		Check(FileSystem::GetRealFilename("/app0/assets/a.bin") == f.game / "assets/a.bin", "the game's own files");
	}
	Check(Snapshot(f.game) == before, "the game folder is as it was");
}

// Everything the game can ask about its folder, as text.
std::string Everything() {
	std::string text;
	for (const std::string point: {"/app0", "/hostapp"}) {
		for (const char* path: {"", "/", "/assets", "/assets/", "/assets/a.bin", "/ASSETS/A.BIN", "/assets/new.bin", "/none", "/empty",
		                        "/../data", "/../data/x", "/assets/../eboot.bin", "/assets/a.bin/", "/Mixed/case.txt", "/a:b"}) {
			FileSystem::FileStat stat {};
			const int            result = FileSystem::KernelStat((point + path).c_str(), &stat);
			text += point + path + " " + std::to_string(result) + " " + std::to_string(stat.st_size) + " " + std::to_string(stat.st_mode) + " " +
			        std::to_string(stat.st_mtim.tv_sec) + " " + std::to_string(FileSystem::KernelCheckReachability((point + path).c_str())) +
			        " " + Common::PathToString(FileSystem::GetRealFilename(point + path)) + " " + ReadGuest(point + path) + "\n";
			for (const auto& name: List(point + path)) { // not sorted: the order is part of it
				text += "  " + name + "\n";
			}
		}
	}
	return text;
}

void TestNothingChanges() {
	Fixture f("no mods");
	FileSystem::Mount(f.game, "/app0");
	FileSystem::Mount(f.game, "/hostapp");
	const auto before = Everything();
	Check(f.Mount().empty(), "without a mods folder the log is as before");
	Check(Everything() == before, "without a mods folder everything is as before");
	fs::create_directories(f.mods / "assets/deep");
	Check(f.Mount().empty(), "with an empty mods folder the log is as before");
	Check(Everything() == before, "with an empty mods folder everything is as before");
	const auto end = Printed(f.root, [] { FileSystem::PrintGameFolderSummary(); });
	Check(Count(end, "game-folder") == 0 && Count(end, "mod") == 0, "nothing at the end either: " + end);
	WriteHost(f.root / "file", "not a folder");
	for (const auto& path: {f.root / "file", f.root / "nowhere"}) {
		SetSwitch("KYTY_MODS_DIR", Common::PathToString(path));
		const auto text = f.Mount();
		Check(Count(text, "\n") == 1 && Count(text, "KYTY_MODS_DIR") == 1 && Count(text, "nowhere") == 0, "a wrong KYTY_MODS_DIR is said: " + text);
		Check(Everything() == before, "a wrong KYTY_MODS_DIR changes nothing");
	}

	AddMods(f);
	SetSwitch("KYTY_MODS_DIR", Common::PathToString(f.mods));
	SetSwitch("KYTY_MODS", "0");
	const auto log = f.Mount();
	Check(Everything() == before, "KYTY_MODS=0: everything is as before");
	Check(Count(log, "\n") <= 1 && Count(log, "assets") == 0, "KYTY_MODS=0: at most one line");
	SetSwitch("KYTY_MODS", "1");
	f.Mount();
	Check(Everything() != before && ReadGuest("/app0/assets/a.bin") == "the mod's a", "KYTY_MODS=1 is the default");
}

void TestDefaultPlace() {
	Fixture f("the folder the engine runs in");
	AddMods(f);
	f.default_place = true;
	const auto here = fs::current_path();
	fs::current_path(f.root);
	f.Mount();
	Check(ReadGuest("/app0/assets/a.bin") == "the mod's a", "\"mods\" in the folder that the engine runs in");
	fs::current_path(here);
	Check(ReadGuest("/app0/assets/a.bin") == "the mod's a", "and still when that folder changes");
}

void TestLog() {
	Fixture f("log");
	for (int i = 10; i < 35; i++) {
		WriteHost(f.mods / "assets" / ("file" + std::to_string(i) + ".bin"), "x");
	}
	WriteHost(f.mods / "assets/a.bin", "x");
	const auto log = f.Mount();
	Check(Count(log, "26 files") == 1 && Count(log, "assets/") == 20 && Count(log, "assets/a.bin") == 1 && Count(log, "file28.bin") == 1 &&
	          Count(log, "file29.bin") == 0 && Count(log, "6 more") == 1,
	      "how many, the first 20, how many more:\n" + log);
	// More names than one block of a folder has: stat, the open folder and what is read from it have one size.
	const int            fd = FileSystem::KernelOpen("/app0/assets", Directory, 0);
	FileSystem::FileStat stat {};
	std::vector<char>    raw(4096);
	Check(fd >= 3 && FileSystem::KernelFstat(fd, &stat) == OK && stat.st_size > 512 && stat.st_size == GuestSize("/app0/assets") &&
	          FileSystem::KernelRead(fd, raw.data(), raw.size()) == stat.st_size && List("/app0/assets").size() == 28,
	      "the size of a folder with many new files");
	Close(fd);
	const auto end = Printed(f.root, [&] {
		ReadGuest("/app0/assets/a.bin");
		ReadGuest("/app0/assets/a.bin");
		ReadGuest("/app0/assets/file10.bin");
		ReadGuest("/app0/assets/b.bin");
		FileSystem::KernelUnlink("/app0/assets/b.bin");
		std::fflush(stdout);
	});
	Check(Count(end, "\n") == 1 && Count(end, "assets/b.bin") == 1, "one line for one refusal: " + end);
	const auto sum = Printed(f.root, [] { FileSystem::PrintGameFolderSummary(); });
	Check(Count(sum, "\n") == 1 && Count(sum, "2 of 26") == 1 && Count(sum, "1 ") >= 1, "one line at the end: " + sum);
	const auto many = Printed(f.root, [] {
		for (int i = 0; i < 100; i++) {
			FileSystem::KernelUnlink("/app0/assets/b.bin");
		}
		FileSystem::KernelUnlink("/app0/bad\nmods: name");
	});
	Check(Count(many, "\n") <= 9 && Count(many, "\nmods: name") == 0, "only the first few refusals: " + many);
	Check(Count(Printed(f.root, [] { FileSystem::PrintGameFolderSummary(); }), "102 ") == 1, "all are counted");
}

void TestArchive() {
	Fixture                    f("a game in one .zar file");
	const std::vector<uint8_t> payload(1000, 'z');
	const auto                 archive = f.root / "game.zar";
	Check(ArchiveTests::CreateArchive(archive, payload), "make the .zar");
	WriteHost(f.mods / "assets/subdir/data.bin", "the mod's data");
	WriteHost(f.mods / "assets/subdir/more.bin", "the mod's more");
	f.game = Common::MakeArchivePath(archive);
	const auto log = f.Mount();
	Check(Count(log, "2 files") == 1, "the log: " + log);
	Printed(f.root, [] {
		// The same answers as for a game in a folder.
		const int fd = FileSystem::KernelOpen("/app0/eboot.bin", ReadOnly | Creat, 0777);
		Check(fd >= 3 && Close(fd) == OK, "a file that is there opens for reading with O_CREAT");
		Check(FileSystem::KernelOpen("/app0/eboot.bin", WriteOnly | Creat | Excl, 0777) == KERNEL_ERROR_EEXIST, "it exists already");
		Check(FileSystem::KernelOpen("/app0/none", WriteOnly, 0) == KERNEL_ERROR_ENOENT &&
		          FileSystem::KernelOpen("/app0/none", ReadOnly | Trunc, 0) == KERNEL_ERROR_ENOENT,
		      "a file that is not there is not found");
		for (const int flags: {WriteOnly, ReadWrite, ReadOnly | Creat, ReadOnly | Trunc}) {
			Check(FileSystem::KernelOpen("/app0/assets", flags, 0777) == KERNEL_ERROR_EISDIR, "a folder is not opened to write");
		}
		Check(FileSystem::KernelMkdir("/app0/assets", 0777) == KERNEL_ERROR_EEXIST && FileSystem::KernelMkdir("/app0/new", 0777) == KERNEL_ERROR_EROFS,
		      "mkdir");
	});
	Check(ReadGuest("/app0/assets/subdir/data.bin") == "the mod's data" && ReadGuest("/app0/assets/subdir/more.bin") == "the mod's more",
	      "the mod's files");
	Check(ReadGuest("/app0/eboot.bin") == ArchiveTests::Eboot, "the .zar's files");
	Check(Sorted(List("/app0/assets/subdir")) == "data.bin more.bin", "listed together: " + Sorted(List("/app0/assets/subdir")));
	Printed(f.root, [] {
		Check(FileSystem::KernelOpen("/app0/eboot.bin", WriteOnly, 0) == KERNEL_ERROR_EROFS &&
		          FileSystem::KernelOpen("/app0/x", WriteOnly | Creat, 0) == KERNEL_ERROR_EROFS &&
		          FileSystem::KernelUnlink("/app0/eboot.bin") == KERNEL_ERROR_EROFS &&
		          FileSystem::KernelUnlink("/app0/assets/subdir/data.bin") == KERNEL_ERROR_EROFS &&
		          FileSystem::KernelUnlink("/download0/../game.zar") == KERNEL_ERROR_ENOENT,
		      "nothing is changed");
	});
	Check(fs::exists(archive), "the .zar is still there");
}

// The streaming calls (sceKernelApr*, sceAmpr*) take paths to ids once and read by id on another thread.
void TestStreaming() {
	Fixture f("streaming");
	WriteHost(f.game / "stream/a.bin", "game a");
	WriteHost(f.game / "stream/b.bin", "game bb");
	WriteHost(f.mods / "stream/a.bin", "the mod's a");
	WriteHost(f.mods / "stream/new.bin", "the mod's new");
	f.Mount();
	Loader::SymbolDatabase symbols;
	Libs::LibKernelApr::InitLibKernel_1_Apr(&symbols);
	Libs::LibAmpr::InitAmpr_1(&symbols);
	const auto find = [&](const char* nid) {
		const auto* symbol = symbols.FindByNid(nid, Loader::SymbolType::Func);
		if (symbol == nullptr) {
			std::fprintf(stderr, "GameFolderTests: no function %s\n", nid);
			std::_Exit(1);
		}
		return symbol->vaddr;
	};
	using Resolve    = int(KYTY_SYSV_ABI*)(const char*, const char* const*, uint32_t, uint32_t*, uint64_t*, uint32_t*);
	using Stat       = int(KYTY_SYSV_ABI*)(uint32_t, FileSystem::FileStat*);
	using Unary      = void(KYTY_SYSV_ABI*)(void*);
	using MakeApr    = void(KYTY_SYSV_ABI*)(void*, void*, void*);
	using SetBuffer  = int(KYTY_SYSV_ABI*)(void*, void*, uint32_t);
	using ReadFile   = int(KYTY_SYSV_ABI*)(void*, uint64_t, uint64_t, uint32_t, void*, uint64_t, uint64_t);
	struct Result {
		int32_t  result;
		uint32_t error_offset;
	};
	using Submit = int(KYTY_SYSV_ABI*)(void*, uint32_t, Result*, uint32_t*);
	using Wait   = int(KYTY_SYSV_ABI*)(uint32_t);

	const char* const paths[] = {"stream/a.bin", "stream/b.bin", "STREAM/new.bin"};
	const std::string want[]  = {"the mod's a", "game bb", "the mod's new"};
	uint32_t          ids[3] {}, error_index = 0;
	uint64_t          sizes[3] {};
	Check(reinterpret_cast<Resolve>(find("w5fcCG+t31g"))("/app0/", paths, 3, ids, sizes, &error_index) == OK, "all three are found");
	for (int i = 0; i < 3; i++) {
		FileSystem::FileStat stat {};
		Check(sizes[i] == want[i].size() && reinterpret_cast<Stat>(find("ApkYaHb8Sek"))(ids[i], &stat) == OK &&
		          stat.st_size == static_cast<int64_t>(want[i].size()),
		      Name("the size of", paths[i]));
		std::array<uint64_t, 5>   header {};
		std::array<uint32_t, 256> data {};
		std::string               got(want[i].size(), '\0');
		Result                    result {1, 1};
		uint32_t                  id = 0;
		reinterpret_cast<Unary>(find("8aI7R7WaOlc"))(header.data());
		reinterpret_cast<MakeApr>(find("a8uLzYY--tM"))(header.data(), &header[3], &header[4]);
		Check(reinterpret_cast<SetBuffer>(find("N-FSPA4S3nI"))(header.data(), data.data(), sizeof(data)) == OK &&
		          reinterpret_cast<ReadFile>(find("mQ16-QdKv7k"))(header.data(), reinterpret_cast<uint64_t>(&header[3]),
		                                                         reinterpret_cast<uint64_t>(&header[4]), ids[i], got.data(), got.size(), 0) == OK &&
		          reinterpret_cast<Submit>(find("ASoW5WE-UPo"))(header.data(), 3, &result, &id) == OK &&
		          reinterpret_cast<Wait>(find("rqwFKI4PAiM"))(id) == OK && result.result == OK && got == want[i],
		      Name("the bytes of", paths[i]) + ": " + got);
	}
}

void TestThreads() {
	Fixture f("several threads");
	AddMods(f);
	f.Mount();
	std::atomic<int>         wrong {0};
	std::vector<std::thread> threads;
	Printed(f.root, [&] {
		for (int t = 0; t < 4; t++) {
			threads.emplace_back([&] {
				for (int i = 0; i < 50; i++) {
					wrong += ReadGuest("/app0/assets/a.bin") != "the mod's a";
					wrong += ReadGuest("/app0/assets/b.bin") != "game bb";
					wrong += FileSystem::KernelUnlink("/app0/assets/b.bin") != KERNEL_ERROR_EROFS;
				}
			});
		}
		for (auto& thread: threads) {
			thread.join();
		}
	});
	Check(wrong == 0, "every thread gets the same files");
}

} // namespace

// What the file system and the streaming code call in the rest of the engine.
namespace Libs::Posix {
KYTY_SYSV_ABI int* GetErrorAddr() {
	static thread_local int error = 0;
	return &error;
}
} // namespace Libs::Posix
namespace Libs::Network::Net {
bool KYTY_SYSV_ABI IsSocket(int /*s*/) {
	return false;
}
int KYTY_SYSV_ABI SocketClose(int /*s*/) {
	return 0;
}
int64_t KYTY_SYSV_ABI Send(int /*s*/, const void* /*buf*/, uint64_t /*len*/, int /*flags*/) {
	return 0;
}
int64_t KYTY_SYSV_ABI Recv(int /*s*/, void* /*buf*/, uint64_t /*len*/, int /*flags*/) {
	return 0;
}
} // namespace Libs::Network::Net
namespace Libs::Graphics {
void NoteStreamingThrash() noexcept {}
bool HostMemoryQueryReadable(uint64_t /*addr*/, uint64_t requested_size, uint64_t& readable_size) {
	readable_size = requested_size;
	return true;
}
} // namespace Libs::Graphics
namespace Libs::LibKernel {
uint64_t KYTY_SYSV_ABI KernelGetProcessTimeCounter() {
	return 0;
}
namespace EventQueue {
int KYTY_SYSV_ABI KernelTriggerEvent(KernelEqueue /*eq*/, uintptr_t /*ident*/, int16_t /*filter*/, void* /*trigger_data*/) {
	return OK;
}
} // namespace EventQueue
namespace Memory {
void InvalidateMemory(uint64_t /*vaddr*/, uint64_t /*size*/) {}
int KYTY_SYSV_ABI KernelMunmap(uint64_t /*vaddr*/, size_t /*len*/) {
	return OK;
}
int MapAutomaticMemory(uint64_t /*vaddr*/, size_t /*size*/, int /*type*/, int /*prot*/) {
	return OK;
}
int AllocateDirectMemory(int64_t /*search_start*/, int64_t /*search_end*/, size_t /*size*/, size_t /*alignment*/, int /*memory_type*/,
                         int64_t* /*phys_addr_out*/, bool /*automatic*/) {
	return OK;
}
int KYTY_SYSV_ABI KernelMapDirectMemory2(void** /*addr*/, size_t /*len*/, int /*type*/, int /*prot*/, int /*flags*/,
                                         int64_t /*direct_memory_start*/, size_t /*alignment*/) {
	return OK;
}
} // namespace Memory
} // namespace Libs::LibKernel

// With names of cases ("overlay streaming") only those.
int main(int argc, char** argv) {
	Common::InitializeThreads();
	Common::Subsystems subsystems;
	subsystems.Initialize<Config::Lifecycle>();
	Config::ConfigOptions options;
	options.printf_direction = Config::LogDirection::Silent;
	Config::Load(options);
	subsystems.Initialize<Log::Lifecycle>();

	const std::pair<std::string_view, void (*)()> cases[] = {
	    {"read-only", TestReadOnly},    {"reading", TestReadOnlyStillReads}, {"own-writes", TestOwnWrites}, {"read-only-off", TestReadOnlyOff},
	    {"no-mods", TestNothingChanges}, {"overlay", TestOverlay},           {"escapes", TestEscapes},      {"conflicts", TestConflicts},
	    {"place", TestDefaultPlace},     {"log", TestLog},                   {"archive", TestArchive},      {"streaming", TestStreaming},
	    {"threads", TestThreads},        {"code", TestCode},                 {"limits", TestLimits},
	    {"climb", TestClimb},            {"climb-on", TestClimbOn}};
	if (argc == 2 && std::string_view(argv[1]) == "timing") {
		Timing();
		std::_Exit(0);
	}
	for (const auto& [name, run]: cases) {
		if (argc < 2 || std::find(argv + 1, argv + argc, name) != argv + argc) {
			run();
		}
	}

	std::printf("GameFolderTests: %d checks failed\n", g_failed);
	std::fflush(stdout);
	std::_Exit(g_failed == 0 ? 0 : 1); // the streaming code's thread is still there
}
