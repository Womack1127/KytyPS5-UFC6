// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The part of windows.h that windowsSchedule.cpp uses, for the test elsewhere than on Windows. The values are Windows' own.
#ifndef TESTS_WINDOWSSCHEDULE_WINDOWS_H_
#define TESTS_WINDOWSSCHEDULE_WINDOWS_H_

#include <cstdint>

using ULONG  = uint32_t;
using DWORD  = uint32_t;
using BOOL   = int;
using HANDLE = void*;
using LPVOID = void*;

enum PROCESS_INFORMATION_CLASS { ProcessMemoryPriority = 0, ProcessPowerThrottling = 4 };

#define PROCESS_POWER_THROTTLING_CURRENT_VERSION 1
#define PROCESS_POWER_THROTTLING_EXECUTION_SPEED 0x1

struct PROCESS_POWER_THROTTLING_STATE {
	ULONG Version;
	ULONG ControlMask;
	ULONG StateMask;
};

#define NORMAL_PRIORITY_CLASS       0x20
#define IDLE_PRIORITY_CLASS         0x40
#define HIGH_PRIORITY_CLASS         0x80
#define REALTIME_PRIORITY_CLASS     0x100
#define BELOW_NORMAL_PRIORITY_CLASS 0x4000
#define ABOVE_NORMAL_PRIORITY_CLASS 0x8000

#endif // TESTS_WINDOWSSCHEDULE_WINDOWS_H_
