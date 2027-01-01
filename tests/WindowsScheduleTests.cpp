// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// What the engine asks of Windows' scheduler (windowsSchedule.cpp), against a small model of Windows: the engine's code runs
// as it is, on every system, and its calls end in the model. What counts is what the model holds afterwards, and that the
// line for the log says the same.
// On Windows the real calls are made too.
#include "common/common.h"
#include "common/switches.h"
#include "graphics/host_gpu/renderer/coreRank.h"
#include "graphics/host_gpu/renderer/threadSampler.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef min
#undef max
#else
#include "windowsSchedule/stubs/windows.h"
#endif

namespace {

void Check(bool condition, const std::string& text) {
	if (!condition) {
		std::fprintf(stderr, "WindowsScheduleTests: %s\n", text.c_str());
		std::abort();
	}
}

void SetSwitch(const char* name, const char* value) {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	(void)_putenv_s(name, value != nullptr ? value : "");
#else
	(void)(value != nullptr ? setenv(name, value, 1) : unsetenv(name));
#endif
}

// Windows, as far as these calls go. The numbers are written out here on purpose.
struct Model {
	ULONG known        = 1 | 4; // The kinds of power saving it knows; Windows 10: 1.
	bool  has_power    = true;  // The call exists.
	bool  tells_power  = true;  // The state can be read back.
	bool  forgets      = false; // Says yes, and holds nothing.
	DWORD raise_error  = 0;
	DWORD power_errors = 0; // Counts up, so that a wrong error number shows.

	ULONG control        = 0;
	ULONG state          = 0;
	DWORD priority       = 0x20;
	DWORD last_error     = 0;
	int   power_calls    = 0;
	int   priority_calls = 0;

	[[nodiscard]] bool Off(ULONG kind) const { return (control & kind) != 0 && (state & kind) == 0; }

	bool Fail(DWORD error) {
		last_error = error;
		return false;
	}
	bool SetPower(int kind, const void* data, DWORD size) {
		power_calls++;
		ULONG given[3];
		if (!has_power) {
			return Fail(1 + power_errors++);
		}
		if (kind != 4 || size != sizeof(given)) {
			return Fail(87);
		}
		std::memcpy(given, data, sizeof(given));
		if (given[0] != 1 || (given[1] & ~known) != 0 || (given[2] & ~given[1]) != 0) {
			return Fail(87);
		}
		control = forgets ? 0 : given[1];
		state   = forgets ? 0 : given[2];
		return true;
	}
	bool GetPower(int kind, void* data, DWORD size) {
		ULONG given[3];
		if (!has_power || !tells_power || kind != 4 || size != sizeof(given)) {
			return Fail(50);
		}
		std::memcpy(given, data, sizeof(given));
		if (given[0] != 1) {
			return Fail(87);
		}
		given[1] = control;
		given[2] = state;
		std::memcpy(data, given, sizeof(given));
		return true;
	}
	bool SetPriority(DWORD wanted) {
		priority_calls++;
		if (raise_error != 0) {
			return Fail(raise_error);
		}
		priority = wanted;
		return true;
	}
} g_model;

HANDLE ModelProcess() { return &g_model; }
BOOL   ModelSet(HANDLE process, PROCESS_INFORMATION_CLASS kind, LPVOID data, DWORD size) {
    return process == &g_model && g_model.SetPower(static_cast<int>(kind), data, size) ? 1 : 0;
}
BOOL ModelGet(HANDLE process, PROCESS_INFORMATION_CLASS kind, LPVOID data, DWORD size) {
	return process == &g_model && g_model.GetPower(static_cast<int>(kind), data, size) ? 1 : 0;
}
BOOL  ModelSetClass(HANDLE process, DWORD priority) { return process == &g_model && g_model.SetPriority(priority) ? 1 : 0; }
DWORD ModelGetClass(HANDLE process) { return process == &g_model ? g_model.priority : 0; }
DWORD ModelError() { return g_model.last_error; }

} // namespace

// The engine's file once more, as Windows builds it, under another name and with the model behind its calls.
#pragma push_macro("KYTY_PLATFORM")
#undef KYTY_PLATFORM
#define KYTY_PLATFORM         KYTY_PLATFORM_WINDOWS
#define WindowsSchedule       WindowsScheduleModel
#define GetCurrentProcess     ModelProcess
#define SetProcessInformation ModelSet
#define GetProcessInformation ModelGet
#define SetPriorityClass      ModelSetClass
#define GetPriorityClass      ModelGetClass
#define GetLastError          ModelError
#include "common/windowsSchedule.cpp" // NOLINT(bugprone-suspicious-include)
#undef GetLastError
#undef GetPriorityClass
#undef SetPriorityClass
#undef GetProcessInformation
#undef SetProcessInformation
#undef GetCurrentProcess
#undef WindowsSchedule
#pragma pop_macro("KYTY_PLATFORM")

namespace Common::WindowsSchedule {
std::string Ask(bool enough_cores); // The real one.
} // namespace Common::WindowsSchedule

namespace {

std::string AskModel(const Model& windows, const char* power, const char* priority, bool enough_cores = true) {
	g_model = windows;
	SetSwitch("KYTY_WIN_POWER", power);
	SetSwitch("KYTY_WIN_PRIORITY", priority);
	const auto line = Common::WindowsScheduleModel::Ask(enough_cores);
	SetSwitch("KYTY_WIN_POWER", nullptr);
	SetSwitch("KYTY_WIN_PRIORITY", nullptr);
	return line;
}

void CheckLine(const std::string& line, const std::string& expected) {
	Check(line == "windows-sched: " + expected + "\n", "wrong line: " + line + "expected: " + expected);
}

void TestOff() {
	for (const char* off: {static_cast<const char*>(nullptr), "0", "off"}) {
		CheckLine(AskModel({}, off, off), "power saving off: not asked, now: Windows decides; priority: not asked, now: normal");
		Check(g_model.power_calls == 0 && g_model.priority_calls == 0, "off, but asked");
	}
	// Set by something else before: said as it is.
	Model eco;
	eco.control = eco.state = 1;
	eco.priority            = 0x40;
	CheckLine(AskModel(eco, nullptr, nullptr),
	          "power saving off: not asked, now: power saving is ON for speed; priority: not asked, now: idle");
}

void TestPower() {
	CheckLine(AskModel({}, "1", nullptr),
	          "power saving off: asked speed+timers, Windows said yes, now: speed+timers; priority: not asked, now: normal");
	Check(g_model.Off(1) && g_model.Off(4) && g_model.power_calls == 1 && g_model.priority_calls == 0, "Windows 11");

	Model eco; // Slowed before: not any more.
	eco.control = eco.state = 1;
	(void)AskModel(eco, "1", nullptr);
	Check(g_model.Off(1) && g_model.Off(4), "the slowing stayed");

	Model ten; // The timers are unknown to Windows 10: the speed is still asked for.
	ten.known = 1;
	CheckLine(AskModel(ten, "1", nullptr),
	          "power saving off: asked speed+timers, Windows said no (error 87), asked speed alone, Windows said yes, now: speed; "
	          "priority: not asked, now: normal");
	Check(g_model.Off(1) && !g_model.Off(4) && g_model.power_calls == 2, "Windows 10");

	Model old;
	old.has_power = false;
	CheckLine(AskModel(old, "1", nullptr),
	          "power saving off: asked speed+timers, Windows said no (error 1), asked speed alone, Windows said no (error 2), now: "
	          "this Windows does not tell (error 50); priority: not asked, now: normal");

	Model forgets; // The answer alone proves nothing.
	forgets.forgets = true;
	CheckLine(AskModel(forgets, "1", nullptr),
	          "power saving off: asked speed+timers, Windows said yes, now: Windows decides; priority: not asked, now: normal");

	Model silent;
	silent.tells_power = false;
	CheckLine(AskModel(silent, "1", nullptr),
	          "power saving off: asked speed+timers, Windows said yes, now: this Windows does not tell (error 50); priority: not "
	          "asked, now: normal");
	Check(g_model.Off(1) && g_model.Off(4), "a Windows that does not tell");
}

void TestPriority() {
	const std::string power = "power saving off: not asked, now: Windows decides; priority: ";
	const struct {
		DWORD       before;
		bool        asked;
		DWORD       after;
		const char* name;
	} rows[] = {{0x40, true, 0x8000, "idle"},          {0x4000, true, 0x8000, "below normal"}, {0x20, true, 0x8000, "normal"},
	            {0x8000, false, 0x8000, "above normal"}, {0x80, false, 0x80, "high"},          {0x100, false, 0x100, "realtime"},
	            {0, true, 0x8000, "unknown"}};
	for (const auto& row: rows) {
		for (const char* level: {"1", "2"}) {
			Model windows;
			windows.priority = row.before;
			CheckLine(AskModel(windows, nullptr, level),
			          power + (row.asked ? "asked above normal, Windows said yes, now: above normal"
			                             : std::string("not asked, high enough, now: ") + row.name));
			Check(g_model.priority == row.after && g_model.priority_calls == (row.asked ? 1 : 0) && g_model.power_calls == 0,
			      std::string("priority, was ") + row.name);
		}
		Model windows;
		windows.priority = row.before;
		CheckLine(AskModel(windows, nullptr, nullptr), power + "not asked, now: " + row.name);
	}
	CheckLine(AskModel({}, nullptr, "1", false),
	          power + "not asked, too few cores (KYTY_WIN_PRIORITY=2 asks anyway), now: normal");
	Check(g_model.priority_calls == 0, "raised on a small CPU");
	CheckLine(AskModel({}, nullptr, "2", false), power + "asked above normal, Windows said yes, now: above normal");

	Model refuses;
	refuses.raise_error = 5;
	CheckLine(AskModel(refuses, nullptr, "1"), power + "asked above normal, Windows said no (error 5), now: normal");
}

void TestWrongValues() {
	CheckLine(AskModel({}, "yes", "3"),
	          "power saving off: not asked, now: Windows decides; priority: not asked, now: normal; KYTY_WIN_POWER=yes not understood, use 0 "
	          "or 1; KYTY_WIN_PRIORITY=3 not understood, use 0, 1 or 2");
	for (const char* wrong: {"2", "11", "-1", "on", "1 "}) {
		(void)AskModel({}, wrong, nullptr);
		Check(g_model.power_calls == 0, std::string("KYTY_WIN_POWER taken as on: ") + wrong);
	}
}

} // namespace

namespace {

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS

// The real calls. What this Windows does is not known beforehand: the line has to say what windows.h's calls say.
void TestRealCalls() {
	const auto process = GetCurrentProcess();
	const auto before  = GetPriorityClass(process);
	(void)SetPriorityClass(process, NORMAL_PRIORITY_CLASS);
	SetSwitch("KYTY_WIN_POWER", "1");
	SetSwitch("KYTY_WIN_PRIORITY", "2");
	const auto line = Common::WindowsSchedule::Ask(false);
	std::printf("  this Windows: %s", line.c_str());
	const auto said = [&line](const std::string& part) { return line.find(part) != std::string::npos; };

	Check(said("asked above normal, Windows said yes, now: above normal") &&
	          GetPriorityClass(process) == ABOVE_NORMAL_PRIORITY_CLASS,
	      "the priority");
	PROCESS_POWER_THROTTLING_STATE held {};
	held.Version    = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
	const bool told = GetProcessInformation(process, ProcessPowerThrottling, &held, sizeof(held)) != 0;
	Check(told != said("does not tell"), "whether this Windows tells its power saving state");
	if (told) {
		std::printf("  power saving state: control %lu, state %lu\n", held.ControlMask, held.StateMask);
		const auto off = held.ControlMask & ~held.StateMask & 5u;
		Check(said(off == 5 ? "now: speed+timers;" : off == 1 ? "now: speed;" : off == 4 ? "now: timers;" : "now: Windows decides"),
		      "the power saving state");
		Check((held.StateMask & 5u) == 0, "power saving was turned ON");
	}
	// Asked once more without the engine's code: the same answer.
	PROCESS_POWER_THROTTLING_STATE wanted {PROCESS_POWER_THROTTLING_CURRENT_VERSION, 1 | 4, 0};
	const bool                     yes =
	    SetProcessInformation(process, ProcessPowerThrottling, &wanted, sizeof(wanted)) != 0;
	Check(yes == said("asked speed+timers, Windows said yes"), "whether this Windows accepts it");
	(void)SetPriorityClass(process, before);
	SetSwitch("KYTY_WIN_POWER", nullptr);
	SetSwitch("KYTY_WIN_PRIORITY", nullptr);
}

#else

void TestRealCalls() {
	std::printf("  (the real calls: only on Windows, left out here)\n");
}

#endif

} // namespace

int main() {
	TestOff();
	TestPower();
	TestPriority();
	TestWrongValues();
	TestRealCalls();
	std::printf("WindowsScheduleTests: passed\n");
	return 0;
}
