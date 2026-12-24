// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_THREADSAMPLER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_THREADSAMPLER_H_

#include <atomic>
#include <cstdint>

namespace Libs::Graphics {

// Physical cores of the CPU, and how many of them are of its fastest kind (all of them, except on CPUs
// with efficiency cores). Both 0 when unknown.
struct HostCores {
	uint32_t all  = 0;
	uint32_t fast = 0;
};
HostCores CountHostCores();

// Debugging aid (Windows): with KYTY_DEBUG_SAMPLE_GPU=<period in microseconds> (values below 100
// select 500), a helper thread samples the calling thread's call stack and writes each 10-second
// window's stacks to sample-<name>-<window>.txt in the working directory, as module+offset
// frames (innermost first) for llvm-symbolizer. The sampled thread stops only while its
// registers and the top of its stack are copied. Call it from the thread to sample.
void StartThreadSampler(const char* name);

// KYTY_GPU_CORE=<physical core>: gives the calling thread that core to itself (Windows). The number
// counts the fast cores first (RankCores). Other
// threads pass their own variable (KYTY_SPEC_CORE, KYTY_SUBMIT_CORE) and log label.
// `value`: the switch's text (KYTY_GETENV("KYTY_GPU_CORE") etc.; the share build needs the name there).
void ReserveCoreForCurrentThread(const char* value, const char* label);

// Core guard hooks (off unless KYTY_CORE_GUARD=1 or KYTY_CORE_GUARD=watch).
void CoreGuardNoteWindowFocus(bool focused) noexcept;
void CoreGuardNoteFrame() noexcept;
void StopCoreGuards() noexcept;

// Debugging aid (Windows): with KYTY_DEBUG_DUMP_THREADS=<seconds>, a helper thread writes the call
// stacks of all the process's threads to thread-dump-<n>.txt every <seconds>, one "# tid=... name=..."
// line and one sampler-format stack per thread, to see what a stalled game waits on.
void StartThreadDumper();

// Prints the call stacks of the emulator's own graphics threads to the log (Windows): for a report of a
// freeze, which otherwise ends in a log that says nothing. At most four times a session.
void LogThreadStacks(const char* reason);

// Frames of the game so far (RenderContext::TickFrame).
inline std::atomic<uint64_t> g_game_frames {0};
// Watches g_game_frames: when a running game brings no new frame for 12 s, prints one line and
// LogThreadStacks, so that a frozen game's log says where it stands (Windows). KYTY_FREEZE_REPORT=0
// turns it off.
void StartFreezeReporter();

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_THREADSAMPLER_H_
