// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef KYTY_GRAPHICS_SHADER_RECOMPILER_BACKEND_SPIRV_SPIRVCOORDFIX_H_
#define KYTY_GRAPHICS_SHADER_RECOMPILER_BACKEND_SPIRV_SPIRVCOORDFIX_H_

#include <cstdint>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::Spirv {

// A guest program can hand both picture coordinates to an image instruction in one register, 16 bits each. The
// translation then holds  pack = x | (y << 16)  followed by  (pack & 0xffff, (pack >> 16) & 0xffff)  as the coordinate.
// On a Radeon RX 580 (AMD's driver 26.11.2) that round trip gives (x, x): only a diagonal line of the picture is drawn
// (issue #43). This rewrites such a coordinate to (x, y) taken from before the packing, as a signed pair, which is what
// the player's card was shown to draw correctly. x and y have to be 16-bit values already (a 16-bit field or "& 0xffff"),
// so the numbers are the same on every card; anything that does not match exactly is left alone.
// Returns the number of image instructions that got a new coordinate (0: the module is unchanged).
uint32_t UnpackPackedImageCoords(std::vector<uint32_t>& spirv);

} // namespace Libs::Graphics::ShaderRecompiler::Spirv

#endif
