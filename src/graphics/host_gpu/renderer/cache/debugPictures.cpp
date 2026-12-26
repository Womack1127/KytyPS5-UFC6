// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/host_gpu/renderer/cache/debugPictures.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBIWDEF static inline
#include "stb_image_write.h"

namespace Libs::Graphics::DebugPictures {

namespace {

uint32_t Word(const uint8_t* p) {
	uint32_t v = 0;
	std::memcpy(&v, p, 4);
	return v;
}

uint16_t Half(const uint8_t* p) {
	uint16_t v = 0;
	std::memcpy(&v, p, 2);
	return v;
}

// A float of `mantissa_bits` mantissa and 5 exponent bits without a sign (B10G11R11), or with one (16-bit half).
float SmallFloat(uint32_t bits, uint32_t mantissa_bits, bool has_sign) {
	const uint32_t mantissa = bits & ((1u << mantissa_bits) - 1u);
	const uint32_t exponent = (bits >> mantissa_bits) & 0x1fu;
	const bool     negative = has_sign && ((bits >> (mantissa_bits + 5u)) & 1u) != 0;
	const float    scale    = static_cast<float>(1u << mantissa_bits);
	float          value    = 0.0f;
	if (exponent == 0) {
		value = std::ldexp(static_cast<float>(mantissa) / scale, -14);
	} else if (exponent == 31) {
		value = mantissa == 0 ? 1.0e30f : 0.0f; // infinity is shown as white, not-a-number as black
	} else {
		value = std::ldexp(1.0f + static_cast<float>(mantissa) / scale, static_cast<int>(exponent) - 15);
	}
	return negative ? -value : value;
}

uint8_t Shown(float linear) {
	if (!(linear > 0.0f)) {
		return 0;
	}
	return static_cast<uint8_t>(std::lround(std::pow(std::min(linear, 1.0f), 1.0f / 2.2f) * 255.0f));
}

} // namespace

uint32_t BytesPerPixel(Layout layout) {
	switch (layout) {
		case Layout::Rgba8:
		case Layout::Bgra8:
		case Layout::A2B10G10R10:
		case Layout::A2R10G10B10:
		case Layout::B10G11R11Float:
		case Layout::Rg16:
		case Layout::Rg16Float:
		case Layout::R32Float:
		case Layout::R32Uint: return 4;
		case Layout::Rgba16:
		case Layout::Rgba16Float: return 8;
		case Layout::R8: return 1;
		case Layout::Rg8:
		case Layout::R16:
		case Layout::R16Float: return 2;
		case Layout::None: break;
	}
	return 0;
}

std::vector<uint8_t> ToRgb(Layout layout, uint32_t width, uint32_t height, std::span<const uint8_t> data) {
	const uint64_t bytes  = BytesPerPixel(layout);
	const uint64_t pixels = static_cast<uint64_t>(width) * height;
	if (bytes == 0 || pixels == 0 || data.size() < pixels * bytes) {
		return {};
	}
	std::vector<uint8_t> rgb(pixels * 3u);
	for (uint64_t i = 0; i < pixels; i++) {
		const uint8_t* p = data.data() + i * bytes;
		uint8_t*       o = rgb.data() + i * 3u;
		switch (layout) {
			case Layout::Rgba8: o[0] = p[0], o[1] = p[1], o[2] = p[2]; break;
			case Layout::Bgra8: o[0] = p[2], o[1] = p[1], o[2] = p[0]; break;
			case Layout::A2B10G10R10: {
				const auto v = Word(p);
				o[0] = static_cast<uint8_t>((v & 0x3ffu) >> 2u);
				o[1] = static_cast<uint8_t>(((v >> 10u) & 0x3ffu) >> 2u);
				o[2] = static_cast<uint8_t>(((v >> 20u) & 0x3ffu) >> 2u);
				break;
			}
			case Layout::A2R10G10B10: {
				const auto v = Word(p);
				o[2] = static_cast<uint8_t>((v & 0x3ffu) >> 2u);
				o[1] = static_cast<uint8_t>(((v >> 10u) & 0x3ffu) >> 2u);
				o[0] = static_cast<uint8_t>(((v >> 20u) & 0x3ffu) >> 2u);
				break;
			}
			case Layout::B10G11R11Float: {
				const auto v = Word(p);
				o[0] = Shown(SmallFloat(v & 0x7ffu, 6, false));
				o[1] = Shown(SmallFloat((v >> 11u) & 0x7ffu, 6, false));
				o[2] = Shown(SmallFloat((v >> 22u) & 0x3ffu, 5, false));
				break;
			}
			case Layout::Rgba16: o[0] = p[1], o[1] = p[3], o[2] = p[5]; break;
			case Layout::Rgba16Float:
				o[0] = Shown(SmallFloat(Half(p), 10, true));
				o[1] = Shown(SmallFloat(Half(p + 2), 10, true));
				o[2] = Shown(SmallFloat(Half(p + 4), 10, true));
				break;
			case Layout::R8: o[0] = o[1] = o[2] = p[0]; break;
			case Layout::Rg8: o[0] = p[0], o[1] = p[1], o[2] = 0; break;
			case Layout::R16: o[0] = o[1] = o[2] = p[1]; break;
			case Layout::R16Float: o[0] = o[1] = o[2] = Shown(SmallFloat(Half(p), 10, true)); break;
			case Layout::Rg16: o[0] = p[1], o[1] = p[3], o[2] = 0; break;
			case Layout::Rg16Float:
				o[0] = Shown(SmallFloat(Half(p), 10, true));
				o[1] = Shown(SmallFloat(Half(p + 2), 10, true));
				o[2] = 0;
				break;
			case Layout::R32Float: {
				float f = 0.0f;
				std::memcpy(&f, p, 4);
				o[0] = o[1] = o[2] = Shown(f);
				break;
			}
			case Layout::R32Uint: o[0] = o[1] = o[2] = p[0]; break;
			case Layout::None: break;
		}
	}
	return rgb;
}

bool WritePng(const std::filesystem::path& path, uint32_t width, uint32_t height, std::span<const uint8_t> rgb) {
	if (width == 0 || height == 0 || rgb.size() < static_cast<uint64_t>(width) * height * 3u) {
		return false;
	}
	return stbi_write_png(path.string().c_str(), static_cast<int>(width), static_cast<int>(height), 3, rgb.data(),
	                      static_cast<int>(width) * 3) != 0;
}

} // namespace Libs::Graphics::DebugPictures
