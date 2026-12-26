// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "emulator.h"

#include "common/closing.h"
#include "common/abi.h"
#include "common/assert.h"
#include "common/emulatorConfig.h"
#include "common/file.h"
#include "common/logging/log.h"
#include "common/profiler.h"
#include "common/singleton.h"
#include "common/stringUtils.h"
#include "common/subsystems.h"
#include "common/systemInfo.h"
#include "common/threads.h"
#include "common/switches.h"
#include "graphics/frameReplay.h"
#include "graphics/presentation/systemOverlay.h"
#include "graphics/presentation/window.h"
#include "kernel/fileSystem.h"
#include "kernel/memory.h"
#include "kernel/pthread.h"
#include "kytyGitVersion.h"
#include "libs/agc.h"
#include "libs/audio.h"
#include "libs/controller.h"
#include "libs/libs.h"
#include "libs/network.h"
#include "loader/runtimeLinker.h"
#include "loader/systemContent.h"
#include "loader/timer.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>

namespace Emulator {

static void PrintSystemInfo() {
	const Common::SystemInfo info = Common::GetSystemInfo();

#if defined(__APPLE__)
	static constexpr auto platform_name = "macOS";
#elif KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	static constexpr auto platform_name = "Windows";
#elif KYTY_PLATFORM == KYTY_PLATFORM_LINUX
	static constexpr auto platform_name = "Linux";
#else
	static constexpr auto platform_name = "Unknown";
#endif

	LOGF("Build\n"
	     "  version: %s\n\n"
	     "Host\n"
	     "  os:      %s\n"
	     "  cpu:     %s\n"
	     "  threads: %u\n\n",
	     KYTY_BUILD_LABEL, platform_name, info.ProcessorName.c_str(),
	     std::thread::hardware_concurrency());
	// In every play log, whoever starts the engine.
	std::printf("KytyPS5-UFC6 by Womack1127 (%s). Copyright (C) 2026 Womack1127 and the KytyPS5 contributors, GPL-2.0, "
	            "no warranty. https://github.com/Womack1127/KytyPS5-UFC6\n",
	            KYTY_BUILD_LABEL);
}

static void KytyClose() {
	auto* rt = Common::Singleton<Loader::RuntimeLinker>::Instance();

	rt->Clear();

	LOGF("done!\n");

	Common::Subsystems::EmergencyShutdownActive();
}

static void MountOrCreateDir(const std::filesystem::path& dir, const std::string& point) {
	if (!Common::File::IsDirectoryExisting(dir)) {
		Common::File::CreateDirectories(dir);
	}

	EXIT_NOT_IMPLEMENTED(!Common::File::IsDirectoryExisting(dir));

	Libs::LibKernel::FileSystem::Mount(dir, point);
	auto dir_text = Common::PathToString(dir);
	LOGF("Mounted %s -> %s\n", point.c_str(), dir_text.c_str());
}

static void MountSandboxDirs() {
	std::string title_id;
	if (!Loader::SystemContentParamSfoGetString("TITLE_ID", &title_id) || title_id.empty()) {
		title_id = "UNKNOWN";
	}

	MountOrCreateDir("_DownloadData/" + title_id, "/download0");
	MountOrCreateDir("_TempData/" + title_id, "/temp0");
	MountOrCreateDir("_TempData/" + title_id, "/temp");
}

static bool ClearDirectoryContents(const std::filesystem::path& dir) {
	bool ok = true;

	for (const auto& entry: Common::File::GetDirEntries(dir)) {
		if (entry.name == "." || entry.name == "..") {
			continue;
		}

		auto path = dir / entry.name;

		if (entry.is_file) {
			Common::File::RemoveReadonly(path);
			ok = Common::File::DeleteFile(path) && ok;
		} else {
			ok = ClearDirectoryContents(path) && ok;
			ok = Common::File::DeleteDirectory(path) && ok;
		}
	}

	return ok;
}

static void ClearDebugTextureFolder() {
	const std::string debug_texture_folder = "_Textures";

	if (!Common::File::IsDirectoryExisting(debug_texture_folder)) {
		Common::File::CreateDirectories(debug_texture_folder);
		return;
	}

	if (!ClearDirectoryContents(debug_texture_folder)) {
		LOGF_COLOR(Log::Color::BrightYellow, "TextureDump: failed to completely clear %s\n",
		           debug_texture_folder.c_str());
	}
}

static void Init(const Config::ConfigOptions& cfg, const std::filesystem::path& param_json,
                 Common::Subsystems& subsystems) {
	EXIT_IF(!Common::Thread::IsMainThread());

	subsystems.Initialize<Config::Lifecycle>();
	Config::Load(cfg);
	subsystems.Initialize<Log::Lifecycle>();

	if (!param_json.empty()) {
		Loader::SystemContentLoadParamSfo(param_json);
		if (const auto flexible_memory_size = Loader::SystemContentGetFlexibleMemorySize();
		    flexible_memory_size != 0) {
			Libs::LibKernel::Memory::SetFlexibleMemorySize(flexible_memory_size);
		}
	}
	if (cfg.splash_enabled) {
		Libs::Graphics::InitializeSplashScreen(param_json.parent_path());
	}
	Libs::Graphics::ShowCreditNotice();
	Libs::Graphics::ShowIntro();

	// Initialization order is explicit; destruction is automatic and reversed.
	subsystems.Initialize<Loader::Timer::Lifecycle>();
	subsystems.Initialize<Libs::LibKernel::PthreadLifecycle>();
	subsystems.Initialize<Profiler::Lifecycle>();
	subsystems.Initialize<Libs::Network::Lifecycle>();
	subsystems.Initialize<Libs::LibKernel::Memory::Lifecycle>();
	subsystems.Initialize<Libs::LibKernel::FileSystem::Lifecycle>();
	subsystems.Initialize<Libs::Controller::Lifecycle>();
	subsystems.Initialize<Libs::Audio::Lifecycle>();
	subsystems.Initialize<Libs::Graphics::Lifecycle>();
}

static void LoadElf(const std::filesystem::path& elf, bool dbg_print_reloc = false,
                    const std::filesystem::path& save_name = {}) {
	auto* rt = Common::Singleton<Loader::RuntimeLinker>::Instance();

	auto* program = rt->LoadProgram(
	    Libs::LibKernel::FileSystem::GetRealFilename(Common::PathToGenericString(elf)));

	if (dbg_print_reloc) {
		program->dbg_print_reloc = true;
	}

	if (!save_name.empty()) {
		rt->SaveProgram(program, save_name);
	}
}

static void Execute(const std::filesystem::path& game_patch) {
	auto           patch_path = game_patch;
	Common::Thread guest_thread(
	    [](void* param) {
		    auto* rt = Common::Singleton<Loader::RuntimeLinker>::Instance();
		    rt->Execute(*static_cast<const std::filesystem::path*>(param));
	    },
	    &patch_path);
	Libs::Graphics::WindowRun();
	Common::Closing::Begin();
	std::printf("Closed by the player\n");
	std::fflush(stdout);
	std::quick_exit(0);
}

void Run(const RunOptions& options) {
	const bool replay_mode = !options.frame_replay_dir.empty();
	if (!replay_mode && options.app0_dir.empty()) {
		EXIT("app0 directory is required\n");
	}

	if (!replay_mode && options.elf.empty()) {
		EXIT("ELF is required\n");
	}

	const auto param_json =
	    options.app0_dir.empty() ? std::filesystem::path() : (options.app0_dir / "sce_sys" / "param.json");
	Common::Subsystems subsystems(true);
	Init(options.config, param_json, subsystems);

	if (replay_mode) {
		PrintSystemInfo();
		std::string title_id;
		if (Loader::SystemContentParamSfoGetString("TITLE_ID", &title_id) && !title_id.empty()) {
			Log::WriteToConsoleAndLog(fmt::format("Title ID: {}\n", title_id));
		}
		if (!options.app0_dir.empty()) {
			Libs::LibKernel::FileSystem::Mount(options.app0_dir, "/app0");
			Libs::LibKernel::FileSystem::Mount(options.app0_dir, "/hostapp");
			MountSandboxDirs();
			auto* rt = Common::Singleton<Loader::RuntimeLinker>::Instance();
			Libs::InitAll(rt->Symbols());
			if (!options.elf.empty()) {
				LoadElf(options.elf);
			}
		}
		struct ReplayArgs {
			std::filesystem::path dir;
			uint32_t              frames = 0;
			uint32_t              warmup = 30;
		} args {options.frame_replay_dir, options.frame_replay_frames, options.frame_replay_warmup};
		Common::Thread replay_thread(
		    [](void* param) {
			    const auto* a = static_cast<const ReplayArgs*>(param);
			    Libs::Graphics::FrameReplay::Run(a->dir, a->frames, a->warmup);
		    },
		    &args);
		Libs::Graphics::WindowRun();
		std::quick_exit(0);
	}

	ClearDebugTextureFolder();

	PrintSystemInfo();
	std::string title_id;
	if (Loader::SystemContentParamSfoGetString("TITLE_ID", &title_id) && !title_id.empty()) {
		Log::WriteToConsoleAndLog(fmt::format("Title ID: {}\n", title_id));
	}

	int ok = atexit(KytyClose);
	EXIT_NOT_IMPLEMENTED(ok != 0);

	// Guest threads are still running, so skip KytyClose() and only flush emergency state.
	ok = at_quick_exit(Common::Subsystems::EmergencyShutdownActive);
	EXIT_NOT_IMPLEMENTED(ok != 0);

	Libs::LibKernel::FileSystem::Mount(options.app0_dir, "/app0");
	Libs::LibKernel::FileSystem::Mount(options.app0_dir, "/hostapp");

	MountSandboxDirs();

	auto* rt = Common::Singleton<Loader::RuntimeLinker>::Instance();
	Libs::InitAll(rt->Symbols());

	// KYTY_DEBUG_SAVE_ELF=<host path> also writes the executable as a plain ELF, to disassemble the
	// guest code that KYTY_DEBUG_CALL_COUNTS traces point at.
	const char* save_elf = KYTY_GETENV("KYTY_DEBUG_SAVE_ELF");
	LoadElf(options.elf, false,
	        save_elf != nullptr ? std::filesystem::path(save_elf) : std::filesystem::path());

	Execute(options.game_patch);
}

} // namespace Emulator
