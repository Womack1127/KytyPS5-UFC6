// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "common/windowsSchedule.h"

#include "common/common.h"
#include "common/switches.h"

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef min
#undef max

// Only Windows 11's SDK has it; the call says whether this Windows knows it.
#ifndef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4
#endif
#endif

namespace Common::WindowsSchedule {

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS

namespace {

constexpr ULONG Speed  = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
constexpr ULONG Timers = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;

std::string Error() {
	return "(error " + std::to_string(GetLastError()) + ")";
}

const char* PowerNames(ULONG kinds) {
	switch (kinds & (Speed | Timers)) {
		case Speed | Timers: return "speed+timers";
		case Speed: return "speed";
		default: return "timers";
	}
}

// 0 to `highest`, or -1 for a text that is none of them.
int Level(const char* text, int highest) {
	if (text == nullptr || *text == '\0' || std::string(text) == "off") {
		return 0;
	}
	return text[1] == '\0' && text[0] >= '0' && text[0] <= '0' + highest ? text[0] - '0' : -1;
}

bool StopPowerSaving(ULONG kinds) {
	// A bit in ControlMask alone: this kind is off. In StateMask as well: it is on. In neither: Windows decides.
	PROCESS_POWER_THROTTLING_STATE state {};
	state.Version     = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
	state.ControlMask = kinds;
	return SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state)) != 0;
}

std::string AskPower(int level) {
	std::string text = "power saving off: ";
	if (level != 1) {
		text += "not asked";
	} else if (StopPowerSaving(Speed | Timers)) {
		text += "asked speed+timers, Windows said yes";
	} else {
		// An older Windows does not know the timers and refuses both: ask for the speed alone.
		text += "asked speed+timers, Windows said no " + Error();
		text += StopPowerSaving(Speed) ? ", asked speed alone, Windows said yes" : ", asked speed alone, Windows said no " + Error();
	}
	PROCESS_POWER_THROTTLING_STATE held {};
	held.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
	if (GetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &held, sizeof(held)) == 0) {
		return text + ", now: this Windows does not tell " + Error();
	}
	const auto off = held.ControlMask & ~held.StateMask & (Speed | Timers);
	const auto on  = held.StateMask & (Speed | Timers);
	text += std::string(", now: ") + (off != 0 ? PowerNames(off) : on != 0 ? "" : "Windows decides");
	if (on != 0) {
		text += std::string(off != 0 ? ", " : "") + "power saving is ON for " + PowerNames(on);
	}
	return text;
}

const char* ClassName(DWORD priority) {
	switch (priority) {
		case IDLE_PRIORITY_CLASS: return "idle";
		case BELOW_NORMAL_PRIORITY_CLASS: return "below normal";
		case NORMAL_PRIORITY_CLASS: return "normal";
		case ABOVE_NORMAL_PRIORITY_CLASS: return "above normal";
		case HIGH_PRIORITY_CLASS: return "high";
		case REALTIME_PRIORITY_CLASS: return "realtime";
		default: return "unknown";
	}
}

std::string AskPriority(int level, bool enough_cores) {
	const auto  before = GetPriorityClass(GetCurrentProcess());
	std::string text   = "priority: ";
	if (level == 1 && !enough_cores) {
		text += "not asked, too few cores (KYTY_WIN_PRIORITY=2 asks anyway)";
	} else if (level != 1 && level != 2) {
		text += "not asked";
	} else if (before == ABOVE_NORMAL_PRIORITY_CLASS || before == HIGH_PRIORITY_CLASS || before == REALTIME_PRIORITY_CLASS) {
		text += "not asked, high enough"; // Somebody else set it: never lowered.
	} else if (SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS) != 0) {
		text += "asked above normal, Windows said yes";
	} else {
		text += "asked above normal, Windows said no " + Error();
	}
	return text + ", now: " + ClassName(GetPriorityClass(GetCurrentProcess()));
}

} // namespace

std::string Ask(bool enough_cores) {
	const char* power          = KYTY_GETENV("KYTY_WIN_POWER");
	const char* priority       = KYTY_GETENV("KYTY_WIN_PRIORITY");
	const int   power_level    = Level(power, 1);
	const int   priority_level = Level(priority, 2);
	std::string line           = "windows-sched: " + AskPower(power_level);
	line += "; " + AskPriority(priority_level, enough_cores);
	if (power_level < 0) {
		line += std::string("; KYTY_WIN_POWER=") + power + " not understood, use 0 or 1";
	}
	if (priority_level < 0) {
		line += std::string("; KYTY_WIN_PRIORITY=") + priority + " not understood, use 0, 1 or 2";
	}
	return line + "\n";
}

#endif

void Begin([[maybe_unused]] bool enough_cores) {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	std::printf("%s", Ask(enough_cores).c_str());
	std::fflush(stdout);
#endif
}

} // namespace Common::WindowsSchedule
