// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.
// Also has code from PORTHEON by XAndromedaXR (GPL-2.0).

#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_PERFORMANCEOVERLAY_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_PERFORMANCEOVERLAY_H_

#include "graphics/host_gpu/vulkanCommon.h"

#include <cstdint>

namespace Libs::Graphics {

struct GraphicContext;

// Called for every guest flip that reaches the screen, with the guest's video-out size.
void PerformanceOverlayRecordFlip(uint32_t guest_width, uint32_t guest_height) noexcept;

// Which upscaler made a PS5 Pro upscaling request's picture (renderPssr.cpp). Add values only
// before Count.
enum class PssrUpscaler : uint8_t {
	Linear,         // the engine's own linear stretch: no DLSS or FSR asked for this session
	LinearFallback, // DLSS or FSR was asked for (or is loaded) but did not take this request
	Dlss,           // NVIDIA DLSS super resolution
	Fsr3,           // AMD FSR 3.x through the AMD runtime (fsr.cpp)
	Fsr4,           // AMD FSR 4 through the AMD runtime (fsr.cpp)
	Count
};

// The upscaler's quality mode as the panel names it. Native = the output size (DLAA, FSR's AA mode).
enum class UpscaleQuality : uint8_t { Unknown, UltraPerformance, Performance, Balanced, Quality, UltraQuality, Native };

// The quality mode whose scale is nearest to output / render width (1.0, 1.5, 1.7, 2.0, 3.0): the
// preset the game's request really ran at.
[[nodiscard]] UpscaleQuality UpscaleQualityFromSizes(uint32_t render_width, uint32_t output_width) noexcept;

// Called for every PS5 Pro upscaling request (renderPssr.cpp): the upscaler that ran, its quality
// mode and the render and output sizes.
void PerformanceOverlayRecordPssr(PssrUpscaler upscaler, UpscaleQuality quality, uint32_t render_width,
                                  uint32_t render_height, uint32_t output_width,
                                  uint32_t output_height) noexcept;

// The present mode the swapchain really got: it can differ from the one asked for (Mailbox becomes
// FIFO latest ready or Fifo on AMD's driver, or when the driver does not offer it).
void PerformanceOverlaySetPresentMode(vk::PresentModeKHR mode) noexcept;

[[nodiscard]] bool PerformanceOverlayEnabled() noexcept;
void               TogglePerformanceOverlay() noexcept;
// Switches between the compact and the detailed panel, showing the panel if it was hidden.
void TogglePerformanceOverlayDetails() noexcept;

// The menu over the game (Esc, F9, LB+RB+Start on the pad, or its button with the mouse): back to the game, a few
// settings, diagnostic captures, quit.
// While it is open the keys go to it (systemOverlay.cpp): Up/Down choose a row, Left/Right change
// it, Enter changes it or runs it, F9 or Esc close the menu.
enum class DebugMenuKey { Up, Down, Left, Right, Enter, Close };
[[nodiscard]] bool DebugMenuOpen() noexcept;
void               ToggleDebugMenu(bool all = false) noexcept; // all: with the rows that are for tests only
void               PressDebugMenuKey(DebugMenuKey key) noexcept;
// The mouse moved to, or was clicked at, this place of the picture (0..1). True: it was meant for the menu.
bool               MenuPointer(float x, float y, bool click) noexcept;
// The menu's button is shown (while the mouse moves, and at the start), or the line that says that the game closes.
[[nodiscard]] bool MenuButtonVisible() noexcept;
// From now until the program ends (window.cpp).
void               ShowClosing() noexcept;

// Changes when the panel needs a repaint without a guest flip (toggled, or the guest stalled).
[[nodiscard]] uint64_t PerformanceOverlayRevision() noexcept;

// Adds the panel's fonts (Segoe UI from the Windows font folder, when present) to the current
// ImGui context's font atlas after its default font. Once, right after creating the context.
void PerformanceOverlayLoadFonts();

// Must run between ImGui::NewFrame() and ImGui::Render(), on the present thread while the
// graphics subsystem is alive. Draws in the top-left corner and returns the panel's bottom
// edge, or 0 when hidden.
float DrawPerformanceOverlay(const GraphicContext& graphics, vk::Extent2D extent);

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_PERFORMANCEOVERLAY_H_
