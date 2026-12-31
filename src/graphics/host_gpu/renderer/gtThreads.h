// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTTHREADS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTTHREADS_H_

#include "common/hostStats.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// With KYTY_GT_WHERE: which threads used the processor, in the block of gtWhere.cpp every 30 seconds.
// gt-threads: threads=143 cores=5.2/12 speed=112 | gpu=89 game-482133=71 worker=44 worker2=41 ... rest=63
//   threads= how many there are now.  cores=a/b  a: processors' worth of time that the whole process used, b: how many logical processors this PC has.
//   speed=   how fast the processor ran in this time, in percent of the speed it is sold with (Windows' "% Processor Performance", as the Task Manager
//            shows it). Over 100: it could go faster than that for a while. Well under 100 in a fight: too hot, or saving power. Not there: Windows does not say.
//   Behind the bar the busiest threads, in percent of ONE logical processor (100: it never stopped). A thread near 100 cannot do more, however many
//   processors there are. rest= all others together, and threads that ended meanwhile.
//   The engine's own threads have the names below (main: the game's first thread). game-482133: a thread that the game made, other: one of a driver or
//   another program inside (never with a number). The number is made from the game thread's name: the same name is the same number on every PC and in every run. The report's check for private things knows only the engine's words, so the name itself would be taken out. Which
//   name a number stands for is in the log once, in a line "gt-thread-name: 482133 name" (which a report does not have). "game", "unnamed": it has no name.
namespace Libs::Graphics::GtThreads {

inline constexpr size_t Most = 9;

struct Role {
	std::string_view name, role;
};
inline constexpr Role Roles[] = {
    {"Thread_Gpu", "gpu"}, {"Thread_ForkWorker", "worker"}, {"Thread_ForkWorker2", "worker2"}, {"DrawSpeculator", "ahead"}, {"Thread_Present", "present"}, {"Thread_Render", "record"},
    {"GpuQueueSubmit", "submit"}, {"GpuPriorityOps", "readback"}, {"UploadAssist", "upload"}, {"UploadHelper", "upload"}, {"PipelineLink", "pipeline"}, {"PipelinePrefetch", "pipeline"},
    {"ComputePipelines", "pipeline"}, {"ShaderPrecompile", "shader"}, {"PipelineCacheSave", "pipeline"}, {"Thread_Window", "window"}, {"Thread_Main", "main"}, {"MainThread", "main"},
    {"Job", "Job"}, {"Job1", "Job1"}, {"Job2", "Job2"}, {"Job3", "Job3"}, {"Job4", "Job4"}, {"Job5", "Job5"}, {"Job6", "Job6"}, {"Job7", "Job7"}, {"Job8", "Job8"}};

// (Linux keeps 15 letters of a name.)
[[nodiscard]] inline std::string RoleOf(std::string_view name, bool game) {
	if (name.empty()) {
		return game ? "game" : "unnamed";
	}
	for (const auto& [full, role]: Roles) {
		if (name == full || (name.size() == 15u && full.size() > 15u && full.substr(0, 15) == name)) {
			return std::string(role);
		}
	}
	if (!game) {
		// A thread of a driver or of another program inside: no number from its name. Such a number would tell
		// somebody with a list of names which overlay or driver a player runs, and no report needs that.
		return "other";
	}
	uint64_t hash = 0xcbf29ce484222325ull;
	for (const char c: name) {
		hash = (hash ^ static_cast<uint8_t>(c)) * 0x100000001b3ull;
	}
	return "game-" + std::to_string(100'000u + (hash ^ (hash >> 32u)) % 900'000u);
}

// The thread that prints.
class Report {
public:
	// For the time since the last call; the first one only remembers. speed: percent, 0 or less: not known. `names`: gets the lines "gt-thread-name:" of numbers that are new.
	[[nodiscard]] std::string Line(const Common::ThreadTimes& now, uint64_t wall_ns, double speed, std::string& names) {
		struct Used {
			std::string role;
			uint64_t    ns = 0;
		};
		std::vector<Used> used;
		const bool        first = !m_known;
		uint64_t          named = 0;
		for (const auto& thread: now.threads) {
			// One that was not there in the last list is new: all its time is of this block. (An id can be somebody else's by now: then its time went down.)
			const auto before = m_last.find(thread.id);
			const auto was    = before != m_last.end() && before->second <= thread.cpu_ns ? before->second : 0u;
			if (!first && thread.cpu_ns > was) {
				used.push_back({RoleOf(thread.name, thread.game), thread.cpu_ns - was});
				const auto dash = used.back().role.find('-');
				if (dash != std::string::npos && m_said.size() < 200u && m_said.insert(used.back().role).second) {
					std::string safe;
					for (const char c: std::string_view(thread.name).substr(0, 40)) {
						safe += c >= ' ' && c < 127 ? c : '?';
					}
					names += "gt-thread-name: " + used.back().role.substr(dash + 1u) + " " + safe + "\n";
				}
			}
		}
		const auto process = now.process_ns - std::min(m_process, now.process_ns);
		m_last.clear();
		for (const auto& thread: now.threads) {
			m_last[thread.id] = thread.cpu_ns;
		}
		m_process = now.process_ns;
		m_known   = true;
		if (first || wall_ns == 0 || now.threads.empty()) {
			return {};
		}
		std::ranges::stable_sort(used, [](const Used& a, const Used& b) { return a.ns != b.ns ? a.ns > b.ns : a.role < b.role; });
		const auto share = [wall_ns](uint64_t ns) { return static_cast<uint64_t>(100.0 * static_cast<double>(ns) / static_cast<double>(wall_ns) + 0.5); };
		char       head[96];
		std::snprintf(head, sizeof(head), "gt-threads: threads=%zu cores=%.1f/%u", now.threads.size(), static_cast<double>(process) / static_cast<double>(wall_ns), now.logical_cores);
		std::string line = head;
		if (speed > 0 && speed < 1000) {
			line += " speed=" + std::to_string(static_cast<uint32_t>(speed + 0.5));
		}
		line += " |";
		for (size_t i = 0; i < used.size() && i < Most && share(used[i].ns) != 0; i++) {
			line += " " + used[i].role + "=" + std::to_string(share(used[i].ns));
			named += used[i].ns;
		}
		return line + " rest=" + std::to_string(share(process - std::min(process, named))) + "\n";
	}

private:
	std::unordered_map<uint64_t, uint64_t> m_last;
	std::unordered_set<std::string>        m_said;
	uint64_t                               m_process = 0;
	bool                                   m_known   = false;
};

} // namespace Libs::Graphics::GtThreads

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTTHREADS_H_
