// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_COMMON_WINDOWSSCHEDULE_H_
#define EMULATOR_SRC_COMMON_WINDOWSSCHEDULE_H_

#include <string>

// What the engine asks of Windows' scheduler, once at the start, for the whole process. Both off by default:
//   KYTY_WIN_POWER=1     Windows does not slow the game down to save power, and keeps its 1 ms timer, also while the
//                        window is covered or minimized. Costs power and heat then. The launcher sets it in test versions.
//   KYTY_WIN_PRIORITY=1  the game runs before other programs, on CPUs with enough cores for the engine to reserve some
//                        (PlanReservedCores). 2: on every CPU. Other programs (Discord, OBS, a browser) may stutter.
// The "windows-sched:" line says what was asked, what Windows said, and what it holds when asked back.
//
// There is no switch for Windows' multimedia class (MMCSS, "Games"), which puts a thread above all ordinary ones. It is
// for threads that sleep and then do a little. Threads that make or show a frame spin on work of ordinary threads, which
// they would keep from running (Thread_Present does so with the renderer lock held: CommandScheduler::SubmitOpen).
namespace Common::WindowsSchedule {

// Asks for what the switches say and prints the line; whatever Windows answers, the start goes on. Called by main before
// the engine starts, so that the line is there if the start fails. Nothing elsewhere than on Windows.
// `enough_cores`: the engine reserves cores on this CPU.
void Begin(bool enough_cores);

// The same without printing (Windows only).
std::string Ask(bool enough_cores);

} // namespace Common::WindowsSchedule

#endif // EMULATOR_SRC_COMMON_WINDOWSSCHEDULE_H_
