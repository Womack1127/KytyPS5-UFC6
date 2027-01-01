// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CROWD_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CROWD_H_

#include <cstdint>
#include <span>
#include <string>

// The "Reduced" crowd of UFC 6 (launcher: Settings > Graphics > Crowd, or the menu in the game). The game's own switch
// knows all or nothing. The crowd is known here by its vertex shaders (ufc6/lab/HANDOFF.md, 6 December 2026): about
// 1350 draws of a fight's 3750.
// Reduced leaves out the pass that only notes how the crowd moves (for the upscaler and motion blur). Everybody stays.
// Half also draws only the first half of the people of every group. That was Reduced in test 3 and 4, where an RX 6800
// XT showed heavy flicker (GitHub #47): the first half is the same people in every frame and every pass only if the
// game lists them in the same order each time, which is not known. Note measures it. Until then Half is for tests, in
// the menu only.
// KYTY_CROWD_REDUCED=1 starts with Reduced, 2 with Half.
namespace Libs::Graphics::Crowd {

enum class Level { Full, Reduced, Half };

// The crowd's vertex shaders. The first half of a hash is all that the notes have, and enough to tell.
inline constexpr uint32_t PeopleA  = 0x52b4cf2eu;
inline constexpr uint32_t PeopleB  = 0x7ea71c7bu; // the same code, built twice
inline constexpr uint32_t Movement = 0x2ecbace3u; // reads where everybody was one frame ago, too
[[nodiscard]] constexpr bool IsCrowd(uint64_t vertex_hash) noexcept {
	const auto start = static_cast<uint32_t>(vertex_hash >> 32u);
	return start == PeopleA || start == PeopleB || start == Movement;
}

[[nodiscard]] Level Get() noexcept;
void                Set(Level level) noexcept;
// A crowd draw was seen in this session: the crowd is on in the game.
[[nodiscard]] bool Seen() noexcept;

// For every draw, by its shaders' hashes: whether to leave it out (never one that writes depth, which later draws are
// tested against).
[[nodiscard]] bool Skip(uint64_t vertex_hash, uint64_t pixel_hash, bool writes_depth) noexcept;
// How many of the draw's copies to draw.
[[nodiscard]] uint32_t Instances(uint64_t vertex_hash, uint32_t instances) noexcept;

// A crowd draw as Note looks at it. A buffer's record i belongs to person i of the draw, if the buffer is one record
// per person (which of them are is a part of the question).
struct People {
	struct Buffer {
		uint64_t address = 0;
		uint32_t stride  = 0;
		uint32_t records = 0;
	};
	uint64_t                vertex_hash    = 0;
	uint64_t                pixel_hash     = 0;
	uint32_t                index_count    = 0;
	uint32_t                instances      = 0;
	uint32_t                first_instance = 0;
	std::span<const Buffer> buffers;
};
using ReadMemory = bool (*)(uint64_t address, void* data, uint64_t size);

// Whether Note wants this draw (cheap: false for all but a few frames of a session).
[[nodiscard]] bool WantsNote(uint64_t vertex_hash) noexcept;
// Twice in a session, some seconds into the crowd's first fight and a minute later: remembers three frames' crowd draws
// and prints ("crowd-probe:") whether the people of a group are still there in the next frame, and at the same place in
// the list. That tells whether leaving some out by their place flickers, and which buffer knows a person again.
void Note(const People& people, uint64_t frame, ReadMemory read);
[[nodiscard]] std::string LastReport(); // what it printed last, for the test

} // namespace Libs::Graphics::Crowd

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CROWD_H_
