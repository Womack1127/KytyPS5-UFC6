// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_FRAMEREPLAY_H_
#define EMULATOR_SRC_GRAPHICS_FRAMEREPLAY_H_

#include <atomic>
#include <cstdint>
#include <filesystem>

// Offline deterministic replay for KYTY_FRAME_CAPTURE folders (--frame-replay <dir>).
// Runs in a replay thread on top of the normal Kyty Init + Window + RenderContext + GuestGpu stack
// without loading or executing any guest ELF/CPU code.
namespace Libs::Graphics {
class RenderContext;
} // namespace Libs::Graphics

namespace Libs::Graphics::FrameReplay {

extern std::atomic<bool> g_active;

[[nodiscard]] inline bool IsActive() noexcept {
	return g_active.load(std::memory_order_acquire);
}

void Install(RenderContext* context) noexcept;
void NoteEopWrite(uint64_t address, uint64_t size, uint64_t value) noexcept;
// A GPU timestamp the replay is about to write: the captured one when the next expected EOP write is
// this address and size (timestamps differ every run; the game may act on them), else `live`.
[[nodiscard]] uint64_t CapturedTimestamp(uint64_t address, uint64_t size, uint64_t live) noexcept;
void SetGpuWaiting(bool waiting) noexcept;
// The memory a queue's blocked WAIT_REG_MEM reads; 0: the queue moved on.
void NoteBlockedWait(uint32_t queue, uint64_t address) noexcept;

// Replays the capture in `dir` on the current thread, prints timing + determinism stats, and
// requests a clean SDL_EVENT_QUIT when finished. `max_frames == 0` replays all captured frames.
void Run(const std::filesystem::path& dir, uint32_t max_frames = 0, uint32_t warmup_frames = 30);

} // namespace Libs::Graphics::FrameReplay

#endif // EMULATOR_SRC_GRAPHICS_FRAMEREPLAY_H_
