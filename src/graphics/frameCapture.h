// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_FRAMECAPTURE_H_
#define EMULATOR_SRC_GRAPHICS_FRAMECAPTURE_H_

#include <atomic>
#include <cstdint>
#include <string>

// KYTY_FRAME_CAPTURE=<dir> (cloud-25): records a stretch of frames for an offline replay. Armed from
// the F9 menu ("Frame capture"); starts at the next frame boundary and records
// KYTY_FRAME_CAPTURE_FRAMES frames (default 600) into <dir>/<date_time>/ (format:
// frameCaptureFormat.h).
//
// Guest writes are seen through one more write watcher per GPU-visible page in the PageManager, so the
// capture composes with the buffer cache's own watchers instead of overriding page protections. A
// page written since the last event is read and stored at the next event (submission, frame, readback
// or map change). Unset, every hook is one atomic load.
namespace Libs::Graphics {
class RenderContext;
} // namespace Libs::Graphics

namespace Libs::Graphics::FrameCapture {

enum class State : uint32_t { Idle = 0, Armed = 1, Active = 2, Done = 3 };

extern std::atomic<uint32_t> g_state;

[[nodiscard]] inline bool IsActive() noexcept {
	return g_state.load(std::memory_order_acquire) == static_cast<uint32_t>(State::Active);
}

[[nodiscard]] inline bool IsArmedOrActive() noexcept {
	const auto s = g_state.load(std::memory_order_acquire);
	return s == static_cast<uint32_t>(State::Armed) || s == static_cast<uint32_t>(State::Active);
}

[[nodiscard]] bool        IsConfigured() noexcept;
[[nodiscard]] std::string MenuStatusText();
void                      ArmFromMenu() noexcept;
void                      Install(RenderContext* context) noexcept;

// Frame boundaries: a flip packet built into a command buffer (AgcDcbSetFlip) ends the frame at the
// next graphics submission; a CPU flip (VideoOutSubmitFlip) ends it at once.
void NoteFlipPacket() noexcept;
void OnGraphicsSubmit(uint64_t draw_addr, uint32_t draw_dw, uint64_t const_addr, uint32_t const_dw);
void OnComputeSubmit(uint32_t queue, uint64_t addr, uint32_t dw);
void OnCpuFlip(int handle, int index, int flip_mode, int64_t flip_arg);

// RenderContext hooks (GPU-visible memory only).
[[nodiscard]] bool OnWriteFault(uint64_t vaddr); // true: the capture's own watcher, now lifted
void               OnGpuReadback(uint64_t vaddr, bool is_write);
void               OnHostWrite(uint64_t vaddr, uint64_t size);
void               OnMap(uint64_t vaddr, uint64_t size);
void               OnUnmap(uint64_t vaddr, uint64_t size);
void               NoteEopWrite(uint64_t address, uint64_t size, uint64_t value) noexcept;

} // namespace Libs::Graphics::FrameCapture

#endif // EMULATOR_SRC_GRAPHICS_FRAMECAPTURE_H_
