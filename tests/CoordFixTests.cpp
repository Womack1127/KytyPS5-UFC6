// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The picture-coordinate fix for the Radeon RX 580 (issue #43): a coordinate that is packed as 16+16 bits and unpacked
// again becomes (x, y) from before the packing, as a signed pair. Everything that is not exactly that stays as it is.
// With a folder name as the only argument the modules are also written there (before and after), for spirv-val.
#include "graphics/shader/recompiler/backend/spirv/spirvCoordFix.h"

#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <vector>

using Libs::Graphics::ShaderRecompiler::Spirv::UnpackPackedImageCoords;

namespace {

void Check(bool condition, const char* text) {
	if (!condition) {
		std::fprintf(stderr, "CoordFixTests: %s\n", text);
		std::fflush(stderr);
		std::_Exit(1);
	}
}

using Words = std::vector<uint32_t>;

void Ins(Words& w, uint32_t op, std::initializer_list<uint32_t> operands) {
	w.push_back((static_cast<uint32_t>(operands.size() + 1u) << 16u) | op);
	w.insert(w.end(), operands);
}

// Ids of the test module.
enum : uint32_t {
	Void = 1, Fn, Uint, V3, V2, Float, V4, ImageType, ImagePtr, Image, InPtr, Gid, C0, C16, CFFFF, C8, F0, Texel, Main, Label,
	G, Gx, Gy, X, Y, Shl, Pack, Lo, Hi0, Hi, Coord, Loaded, Extra, Int, IntPair, Bound
};

struct Shape {
	bool with_int       = false; // the module already has a signed 32-bit integer
	bool with_int_pair  = false; // and a pair of them
	bool int_late       = false; // the signed integer is declared behind the unsigned pair
	bool y_unmasked     = false; // y may be above 0xffff: not our case
	bool shift_8        = false; // packed as 24+8: not our case
	bool swapped_or     = false; // pack = (y << 16) | x
	bool other_use      = false; // the old coordinate is also used by something that is not an image instruction
	bool fetch          = false; // read the picture, not write it
};

Words Build(const Shape& s) {
	Words w {0x07230203u, 0x00010300u, 0u, Bound, 0u};
	Ins(w, 17, {1});                                   // OpCapability Shader
	Ins(w, 14, {0, 1});                                // OpMemoryModel Logical GLSL450
	Ins(w, 15, {5, Main, 0x6e69616du, 0u, Gid});       // OpEntryPoint GLCompute %main "main" %gid
	Ins(w, 16, {Main, 17, 8, 8, 1});                   // OpExecutionMode LocalSize 8 8 1
	Ins(w, 71, {Gid, 11, 28});                         // BuiltIn GlobalInvocationId
	Ins(w, 71, {Image, 34, 0});                        // DescriptorSet 0
	Ins(w, 71, {Image, 33, 0});                        // Binding 0
	Ins(w, 19, {Void});
	Ins(w, 33, {Fn, Void});
	Ins(w, 21, {Uint, 32, 0});
	if (s.with_int && !s.int_late) Ins(w, 21, {Int, 32, 1});
	Ins(w, 23, {V3, Uint, 3});
	Ins(w, 23, {V2, Uint, 2});
	if (s.with_int && s.int_late) Ins(w, 21, {Int, 32, 1});
	if (s.with_int_pair) Ins(w, 23, {IntPair, Int, 2});
	Ins(w, 22, {Float, 32});
	Ins(w, 23, {V4, Float, 4});
	Ins(w, 25, {ImageType, Float, 1, 0, 0, 0, 2, 4});  // 2D storage image, Rgba8
	Ins(w, 32, {ImagePtr, 0, ImageType});
	Ins(w, 59, {ImagePtr, Image, 0});
	Ins(w, 32, {InPtr, 1, V3});
	Ins(w, 59, {InPtr, Gid, 1});
	Ins(w, 43, {Uint, C0, 0});
	Ins(w, 43, {Uint, C16, 16});
	Ins(w, 43, {Uint, CFFFF, 0xffffu});
	Ins(w, 43, {Uint, C8, 8});
	Ins(w, 43, {Float, F0, 0});
	Ins(w, 44, {V4, Texel, F0, F0, F0, F0});
	Ins(w, 54, {Void, Main, 0, Fn});
	Ins(w, 248, {Label});
	Ins(w, 61, {V3, G, Gid});
	Ins(w, 81, {Uint, Gx, G, 0});
	Ins(w, 81, {Uint, Gy, G, 1});
	Ins(w, 203, {Uint, X, Gx, C0, C16});               // x = 16-bit field of gx
	if (s.y_unmasked) {
		Ins(w, 197, {Uint, Y, Gy, C0});                // y = gy | 0: any 32-bit value
	} else {
		Ins(w, 199, {Uint, Y, Gy, CFFFF});             // y = gy & 0xffff
	}
	Ins(w, 196, {Uint, Shl, Y, s.shift_8 ? C8 : C16});
	if (s.swapped_or) {
		Ins(w, 197, {Uint, Pack, Shl, X});
	} else {
		Ins(w, 197, {Uint, Pack, X, Shl});
	}
	Ins(w, 199, {Uint, Lo, Pack, CFFFF});
	Ins(w, 194, {Uint, Hi0, Pack, s.shift_8 ? C8 : C16});
	Ins(w, 199, {Uint, Hi, Hi0, CFFFF});
	Ins(w, 80, {V2, Coord, Lo, Hi});
	Ins(w, 61, {ImageType, Loaded, Image});
	if (s.other_use) Ins(w, 83, {V2, Extra, Coord});   // OpCopyObject
	if (s.fetch) {
		Ins(w, 98, {V4, 40, Loaded, Coord});           // OpImageRead (id 40 is free in this module)
		w[3] = 41;
	} else {
		Ins(w, 99, {Loaded, Coord, Texel});            // OpImageWrite
	}
	Ins(w, 253, {});
	Ins(w, 56, {});
	return w;
}

// The instruction that makes `id`: its word position, or 0.
size_t Def(const Words& w, uint32_t id) {
	bool in_function = false;
	for (size_t at = 5; at < w.size(); at += w[at] >> 16u) {
		const uint32_t op    = w[at] & 0xffffu;
		const uint32_t count = w[at] >> 16u;
		Check(count != 0u && at + count <= w.size(), "a module with a broken instruction came back");
		if (op == 54u) in_function = true;
		const bool typed = in_function ? (op != 248u && op != 99u && op != 253u && op != 56u) : (op == 43u || op == 44u || op == 59u);
		if (typed && count >= 3u && w[at + 2u] == id) return at;
		if (!in_function && (op == 21u || op == 23u) && w[at + 1u] == id) return at;
	}
	return 0;
}

size_t CountOp(const Words& w, uint32_t wanted) {
	size_t n = 0;
	for (size_t at = 5; at < w.size(); at += w[at] >> 16u) {
		if ((w[at] & 0xffffu) == wanted) n++;
	}
	return n;
}

size_t Find(const Words& w, uint32_t wanted) {
	for (size_t at = 5; at < w.size(); at += w[at] >> 16u) {
		if ((w[at] & 0xffffu) == wanted) return at;
	}
	return 0;
}

std::string g_dump;
void Dump(const Words& w, const char* name) {
	if (g_dump.empty()) return;
	if (auto* f = std::fopen((g_dump + "/" + name + ".spv").c_str(), "wb"); f != nullptr) {
		std::fwrite(w.data(), 4, w.size(), f);
		std::fclose(f);
	}
}

// The coordinate of the image instruction must be: a signed pair, cast from an unsigned pair made of X and Y.
void CheckFixed(const Words& before, const Shape& s, const char* name) {
	Words w = before;
	Dump(w, (std::string(name) + "-before").c_str());
	Check(UnpackPackedImageCoords(w) == 1u, "one image instruction should have been changed");
	Dump(w, (std::string(name) + "-after").c_str());
	const size_t image = Find(w, s.fetch ? 98u : 99u);
	Check(image != 0, "the image instruction is gone");
	const uint32_t coord = w[image + (s.fetch ? 4u : 2u)];
	Check(coord != Coord, "the image instruction still uses the packed coordinate");
	const size_t cast = Def(w, coord);
	Check(cast != 0 && (w[cast] & 0xffffu) == 124u, "the new coordinate is not a cast");
	const size_t pair_type = Def(w, w[cast + 1u]);
	Check(pair_type != 0 && (w[pair_type] & 0xffffu) == 23u && w[pair_type + 3u] == 2u, "the new coordinate is not a pair");
	const size_t int_type = Def(w, w[pair_type + 2u]);
	Check(int_type != 0 && (w[int_type] & 0xffffu) == 21u && w[int_type + 2u] == 32u && w[int_type + 3u] == 1u,
	      "the new coordinate is not signed 32-bit");
	Check(int_type < pair_type && pair_type < Find(w, 54u), "the new types are not where types belong");
	const size_t plain = Def(w, w[cast + 3u]);
	Check(plain != 0 && plain < cast && (w[plain] & 0xffffu) == 80u && w[plain + 1u] == V2, "the cast is not from an unsigned pair");
	Check(w[plain + 3u] == X && w[plain + 4u] == Y, "the new coordinate is not (x, y)");
	Check(plain > Def(w, Pack), "the new coordinate comes before x and y exist");
	Check((Def(w, Coord) != 0) == s.other_use, s.other_use ? "the old coordinate is still needed and was removed"
	                                                         : "the old coordinate is not needed and was kept");
	Check(CountOp(w, 21u) == 2u, "there must be exactly one unsigned and one signed integer type");
	Check(CountOp(w, 23u) == 4u, "there must be exactly one new pair type");
	Check(w[3] > before[3] || (s.with_int_pair && w[3] == before[3] + 2u), "the id limit was not raised");
	uint32_t highest = 0;
	for (size_t at = 5; at < w.size(); at += w[at] >> 16u) {
		const uint32_t op = w[at] & 0xffffu;
		if (op == 80u || op == 124u) highest = w[at + 2u] > highest ? w[at + 2u] : highest;
		if (op == 21u || op == 23u) highest = w[at + 1u] > highest ? w[at + 1u] : highest;
	}
	Check(highest < w[3], "an id is at or above the id limit");
	Words again = w;
	Check(UnpackPackedImageCoords(again) == 0u && again == w, "a second run changed the module again");
}

void CheckUntouched(const Shape& s, const char* text) {
	Words w = Build(s);
	const Words before = w;
	Check(UnpackPackedImageCoords(w) == 0u && w == before, text);
}

} // namespace

int main(int argc, char** argv) {
	if (argc > 1) g_dump = argv[1];

	// The case of issue #43, with every way the module can already hold the types.
	CheckFixed(Build({}), {}, "plain");
	CheckFixed(Build({.with_int = true}), {.with_int = true}, "int");
	CheckFixed(Build({.with_int = true, .int_late = true}), {.with_int = true, .int_late = true}, "int-late");
	CheckFixed(Build({.with_int = true, .with_int_pair = true}), {.with_int = true, .with_int_pair = true}, "int-pair");
	CheckFixed(Build({.swapped_or = true}), {.swapped_or = true}, "swapped");
	CheckFixed(Build({.other_use = true}), {.other_use = true}, "other-use");
	CheckFixed(Build({.fetch = true}), {.fetch = true}, "read");

	// Not exactly that case: nothing may change.
	CheckUntouched({.y_unmasked = true}, "a y that can be above 0xffff was rewritten: the numbers would differ");
	CheckUntouched({.shift_8 = true}, "a 24+8 packing was taken for 16+16");

	// Broken input: unchanged, and no crash.
	{
		const Words whole = Build({});
		for (size_t cut = 0; cut < whole.size(); cut++) {
			Words w(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(cut));
			const Words before = w;
			const uint32_t n = UnpackPackedImageCoords(w);
			Check(n == 0u ? w == before : cut + 2u >= whole.size(), "a cut module was rewritten");
		}
		Words w = whole;
		w[0] = 0;
		Check(UnpackPackedImageCoords(w) == 0u, "a module with a wrong magic number was rewritten");
		Words empty;
		Check(UnpackPackedImageCoords(empty) == 0u && empty.empty(), "an empty module was rewritten");
	}
	std::printf("CoordFixTests passed\n");
	return 0;
}
