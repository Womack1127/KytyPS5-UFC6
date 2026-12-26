// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The pictures a player saves with KYTY_DEBUG_CS_PICTURES have to show what the image holds:
// known pixels of each layout come out as the colours they are, and the PNG file is a PNG.
#include "graphics/host_gpu/renderer/cache/debugPictures.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

using namespace Libs::Graphics::DebugPictures;

namespace {

void Check(bool value, const char* message) {
	if (!value) {
		std::fprintf(stderr, "DebugPicturesTests: %s\n", message);
		std::abort();
	}
}

template <class T>
std::vector<uint8_t> Bytes(std::initializer_list<T> values) {
	std::vector<uint8_t> out(values.size() * sizeof(T));
	std::memcpy(out.data(), values.begin(), out.size());
	return out;
}

bool Is(const std::vector<uint8_t>& rgb, size_t pixel, int r, int g, int b) {
	return rgb.size() >= (pixel + 1) * 3 && rgb[pixel * 3] == r && rgb[pixel * 3 + 1] == g && rgb[pixel * 3 + 2] == b;
}

} // namespace

int main() {
	// 8 bits per channel, both orders
	auto rgb = ToRgb(Layout::Rgba8, 2, 1, Bytes<uint8_t>({255, 0, 0, 255, 10, 20, 30, 0}));
	Check(Is(rgb, 0, 255, 0, 0) && Is(rgb, 1, 10, 20, 30), "RGBA8 pixels keep their colours, alpha is left out");
	rgb = ToRgb(Layout::Bgra8, 1, 1, Bytes<uint8_t>({30, 20, 10, 255}));
	Check(Is(rgb, 0, 10, 20, 30), "BGRA8 is turned round");

	// 10 bits per channel: red in the lowest bits (the screen's format in UFC 6), and the other order
	rgb = ToRgb(Layout::A2B10G10R10, 3, 1, Bytes<uint32_t>({0x3ffu, 0x3ffu << 10u, (0x3ffu << 20u) | (3u << 30u)}));
	Check(Is(rgb, 0, 255, 0, 0) && Is(rgb, 1, 0, 255, 0) && Is(rgb, 2, 0, 0, 255), "A2B10G10R10: red, green, blue");
	rgb = ToRgb(Layout::A2R10G10B10, 1, 1, Bytes<uint32_t>({0x3ffu << 20u}));
	Check(Is(rgb, 0, 255, 0, 0), "A2R10G10B10: red is in the upper bits");

	// packed floats: 1.0 is exponent 15 with mantissa 0; 0.5 is exponent 14
	const uint32_t one11 = 15u << 6u, half11 = 14u << 6u, one10 = 15u << 5u;
	rgb = ToRgb(Layout::B10G11R11Float, 2, 1, Bytes<uint32_t>({one11 | (half11 << 11u), one10 << 22u}));
	Check(Is(rgb, 0, 255, 186, 0) && Is(rgb, 1, 0, 0, 255), "B10G11R11: 1.0 is full, 0.5 is 186 on the display curve");

	// 16-bit floats: 1.0 = 0x3c00, 4.0 = 0x4400 (cut to full), -1.0 = 0xbc00 (black)
	rgb = ToRgb(Layout::Rgba16Float, 1, 1, Bytes<uint16_t>({0x3c00, 0x4400, 0xbc00, 0x3c00}));
	Check(Is(rgb, 0, 255, 255, 0), "half floats: above 1 is cut, below 0 is black");
	rgb = ToRgb(Layout::Rgba16, 1, 1, Bytes<uint16_t>({0xffff, 0x8000, 0x0000, 0xffff}));
	Check(Is(rgb, 0, 255, 128, 0), "16-bit whole numbers show their upper 8 bits");

	// one and two channels
	rgb = ToRgb(Layout::R8, 2, 1, Bytes<uint8_t>({7, 200}));
	Check(Is(rgb, 0, 7, 7, 7) && Is(rgb, 1, 200, 200, 200), "one channel is gray");
	rgb = ToRgb(Layout::Rg8, 1, 1, Bytes<uint8_t>({9, 8}));
	Check(Is(rgb, 0, 9, 8, 0), "two channels are red and green");
	rgb = ToRgb(Layout::R32Float, 2, 1, Bytes<float>({1.0f, 0.0f}));
	Check(Is(rgb, 0, 255, 255, 255) && Is(rgb, 1, 0, 0, 0), "a 32-bit float is gray from 0 to 1");
	rgb = ToRgb(Layout::R16Float, 1, 1, Bytes<uint16_t>({0x3800}));
	Check(Is(rgb, 0, 186, 186, 186), "a half float of 0.5 is 186");

	// rows stay in order: a 2x2 picture
	rgb = ToRgb(Layout::R8, 2, 2, Bytes<uint8_t>({1, 2, 3, 4}));
	Check(Is(rgb, 0, 1, 1, 1) && Is(rgb, 1, 2, 2, 2) && Is(rgb, 2, 3, 3, 3) && Is(rgb, 3, 4, 4, 4), "rows from the top");

	// what cannot be shown gives nothing, instead of a wrong picture
	Check(ToRgb(Layout::None, 1, 1, Bytes<uint8_t>({1, 2, 3, 4})).empty(), "an unknown layout gives no picture");
	Check(ToRgb(Layout::Rgba8, 2, 2, Bytes<uint8_t>({1, 2, 3, 4})).empty(), "too little data gives no picture");
	Check(ToRgb(Layout::Rgba8, 0, 5, {}).empty(), "no size gives no picture");
	Check(BytesPerPixel(Layout::None) == 0 && BytesPerPixel(Layout::Rgba16Float) == 8 && BytesPerPixel(Layout::R16) == 2,
	      "bytes per pixel");

	// the file is a PNG of that size
	const auto path = std::filesystem::temp_directory_path() / "kyty_debug_pictures_test.png";
	rgb             = ToRgb(Layout::Rgba8, 2, 1, Bytes<uint8_t>({255, 0, 0, 255, 0, 0, 255, 255}));
	Check(WritePng(path, 2, 1, rgb), "the PNG is written");
	std::ifstream        in(path, std::ios::binary);
	std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), {});
	static const uint8_t magic[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
	Check(file.size() > 33 && std::memcmp(file.data(), magic, 8) == 0 && std::memcmp(file.data() + 12, "IHDR", 4) == 0,
	      "the file starts as a PNG does");
	Check(file[19] == 2 && file[23] == 1 && file[24] == 8 && file[25] == 2, "2x1 pixels, 8 bits, colour");
	in.close();
	std::filesystem::remove(path);
	Check(!WritePng(path, 2, 2, rgb), "too few pixels are not written");

	std::printf("DebugPicturesTests: all passed\n");
	return 0;
}
