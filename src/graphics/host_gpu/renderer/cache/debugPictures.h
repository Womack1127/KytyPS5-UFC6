// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef KYTY_GRAPHICS_DEBUG_PICTURES_H_
#define KYTY_GRAPHICS_DEBUG_PICTURES_H_

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

// Pictures of images on the graphics card, as PNG files a player can attach to a report
// (KYTY_DEBUG_CS_PICTURES, see renderCompute.cpp). Free of Vulkan, so a test can run it.
namespace Libs::Graphics::DebugPictures {

// How one pixel of a downloaded image is stored. None: a layout this cannot show.
enum class Layout {
	None,
	Rgba8,
	Bgra8,
	A2B10G10R10,
	A2R10G10B10,
	B10G11R11Float,
	Rgba16,
	Rgba16Float,
	R8,
	Rg8,
	R16,
	R16Float,
	Rg16,
	Rg16Float,
	R32Float,
	R32Uint,
};

[[nodiscard]] uint32_t BytesPerPixel(Layout layout);

// 8-bit red, green, blue per pixel, rows from the top, from tightly packed pixels. Whole-number
// layouts are shown as they are (16 bits: the upper 8). Float layouts are cut to 0..1 and shown with
// a display curve (gamma 2.2), so a dark scene is still a picture; R32Uint shows its lowest byte.
// One and two channel layouts fill the missing ones with the first (gray) or with 0 (blue).
// Empty when the layout is None or data is too short.
[[nodiscard]] std::vector<uint8_t> ToRgb(Layout layout, uint32_t width, uint32_t height,
                                         std::span<const uint8_t> data);

[[nodiscard]] bool WritePng(const std::filesystem::path& path, uint32_t width, uint32_t height,
                            std::span<const uint8_t> rgb);

} // namespace Libs::Graphics::DebugPictures

#endif /* KYTY_GRAPHICS_DEBUG_PICTURES_H_ */
