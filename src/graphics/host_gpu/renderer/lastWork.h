// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_LASTWORK_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_LASTWORK_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// What the graphics card was given last, kept in every run. When the driver gives up (VK_ERROR_DEVICE_LOST) a few
// "gpu-last: " lines name the best clues for the report form, and "gpu-last-more: " lines everything else for the log:
// each different draw and dispatch the card had not finished, and each shader it saw for the first time shortly before.
//
// KYTY_GPU_LAST=0 turns the notes and these lines off. It does not touch the older reports of a lost device
// (checkpoints, op ring, the driver's fault report): those have switches of their own, and since the lines came they
// are also made where vkQueuePresentKHR, vkAcquireNextImageKHR or the readback queue sees the loss first.
//
// Every thread that records draws has a lane, a ring only it writes: the graphics thread lane 0, a fork worker its
// own. A worker's part of a run counts once the graphics thread puts it into the command buffer (Splice); what a
// worker did for nothing is never in lane 0 and so never in a report. A note costs a few plain stores: no lock, no
// locked instruction, no allocation, no system call. The fields are atomics only because a report on another thread
// reads them while recording goes on; a note overwritten meanwhile is noticed and left out (Read).
//
// This header stands alone on purpose (tests compile drawForker.cpp with it and without the renderer).
namespace Libs::Graphics::LastWork {

// DrainStats::Zone, as numbers (gpuZones.h checks that they are the same).
enum Kind : uint8_t {
	Unmarked       = 0,
	Draw           = 1,
	DrawPredicated = 2, // (Noted as Draw: one look at a thread-local less per draw.)
	Dispatch       = 3,
	DispatchAsync  = 11,
	Kinds          = 12,
	Spliced        = 0xff, // Lane 0 only: a part of a worker's lane goes here.
};

constexpr uint32_t Workers  = 2; // ForkLanes.
constexpr uint64_t RingSize = 16384; // A power of two: more than two fight frames of about 6,000 draws and dispatches.

static_assert(RingSize != 0 && (RingSize & (RingSize - 1)) == 0);

// Kind (8 bits), a draw's vertices or indices (32) and the tick's low 24 bits in one word. The notes of a ring are at most
// a few thousand ticks apart, so 24 bits tell them (TickOf).
constexpr uint32_t TickAt = 40;
[[nodiscard]] constexpr uint64_t Pack(uint8_t kind, uint32_t count, uint64_t tick) noexcept {
	return tick << TickAt | uint64_t {count} << 8u | kind;
}
[[nodiscard]] constexpr uint32_t CountOf(uint64_t what) noexcept {
	return static_cast<uint32_t>(what >> 8u);
}
// The tick that is nearest to `near_by` (before or behind it) with the word's low bits.
[[nodiscard]] constexpr uint64_t TickOf(uint64_t what, uint64_t near_by) noexcept {
	const auto apart = static_cast<int64_t>(((what >> TickAt) - near_by) << TickAt) >> TickAt;
	return near_by + static_cast<uint64_t>(apart);
}

struct Note {
	std::atomic<uint64_t> key {0};    // As GpuZones::Mark: pixel shader (vertex shader without one), compute shader.
	std::atomic<uint64_t> vertex {0}; // Draws: the vertex shader. Spliced: worker << 32 | number of notes.
	std::atomic<uint64_t> what {0};   // Pack.
};

struct alignas(64) Lane {
	std::atomic<uint64_t>    next {0};         // Notes made so far; the newest is at next - 1.
	std::atomic<const void*> writer {nullptr}; // The one thread that writes here (its t_lane's address).
	alignas(64) std::array<Note, RingSize> notes {};
};

inline std::array<Lane, 1 + Workers> g_lanes {};
inline const std::atomic<uint64_t> g_no_tick {0};
// The render scheduler's open tick (MasterSemaphore).
inline std::atomic<const std::atomic<uint64_t>*> g_open_tick {&g_no_tick};
// The newest tick vkQueueSubmit took (submit thread). What was recorded for later ticks never reached the card.
inline std::atomic<uint64_t> g_submitted {0};
inline constinit thread_local Lane* t_lane = nullptr;
inline std::atomic<bool> g_on {false}; // Set once by Start, before anybody records.

// This thread writes `lane` from now on, and nobody else does. Lane 0 follows the thread that records the render
// scheduler's command buffers (one at a time).
inline void Attach(uint32_t lane) noexcept {
	if (!g_on.load(std::memory_order_relaxed)) {
		return;
	}
	auto& own = g_lanes[lane];
	if (t_lane != &own || own.writer.load(std::memory_order_relaxed) != &t_lane) {
		t_lane = &own;
		own.writer.store(&t_lane, std::memory_order_release);
	}
}

inline void Put(Lane& lane, uint64_t key, uint64_t vertex, uint8_t kind, uint32_t count) noexcept {
	const uint64_t next = lane.next.load(std::memory_order_relaxed);
	const uint64_t tick = g_open_tick.load(std::memory_order_relaxed)->load(std::memory_order_relaxed);
	auto&          note = lane.notes[next % RingSize];
	// Release: a reader that sees any of these also sees that `next` had come this far (Read).
	note.key.store(key, std::memory_order_release);
	note.vertex.store(vertex, std::memory_order_release);
	note.what.store(Pack(kind, count, tick), std::memory_order_release);
	lane.next.store(next + 1u, std::memory_order_release);
}

// One draw, dispatch or other piece of GPU work, recorded by this thread right now. `count`: a draw's vertices or
// indices, 0 when the CPU does not know it.
inline void Add(uint8_t kind, uint64_t key, uint64_t vertex = 0, uint32_t count = 0) noexcept {
	auto* const lane = t_lane;
	if (lane == nullptr || lane->writer.load(std::memory_order_relaxed) != &t_lane) {
		return;
	}
	Put(*lane, key, vertex, kind, count);
}

// A worker: where its lane stands. Its draws between two positions are what Splice takes.
[[nodiscard]] inline uint64_t Position() noexcept {
	const auto* const lane = t_lane;
	return lane != nullptr ? lane->next.load(std::memory_order_relaxed) : 0;
}

// The graphics thread, where it puts a worker's commands into its command buffer: the notes [from, to) of that
// worker's lane come here.
inline void Splice(uint32_t worker, uint64_t from, uint64_t to) noexcept {
	if (from != to) {
		Add(Spliced, from, uint64_t {worker} << 32u | (to - from));
	}
}

inline void Submitted(uint64_t tick) noexcept {
	g_submitted.store(tick, std::memory_order_release);
}

// The shaders of a pipeline are used for the first time in this run, now (any thread): `key` and `vertex` as in the
// notes. Known ones are left alone. (Not when the pipeline is made: known compute pipelines are made at the start.)
void NotePipeline(Kind kind, uint64_t key, uint64_t vertex) noexcept;
void NotePipelineAt(uint64_t now_ns, Kind kind, uint64_t key, uint64_t vertex) noexcept;

// For each draw and dispatch: `used` belongs to its pipeline. One look at it, and NotePipeline the first time.
inline void FirstUse(std::atomic<bool>& used, Kind kind, uint64_t key, uint64_t vertex = 0) noexcept {
	if (!used.load(std::memory_order_relaxed)) [[unlikely]] {
		used.store(true, std::memory_order_relaxed);
		NotePipeline(kind, key, vertex);
	}
}

[[nodiscard]] constexpr bool OnValue(const char* text) noexcept {
	return text == nullptr || text[0] != '0' || text[1] != '\0';
}
// KYTY_GPU_LAST (on by default, "0" turns it off, see above).
[[nodiscard]] bool Enabled();
// The render scheduler's ticks: the open one, the newest the card is known to have finished, and an answer of the
// driver's that cannot be one (0: none, see MasterSemaphore::Refresh). Notes count from here on. Stop: before those are
// gone.
void Start(const std::atomic<uint64_t>& open_tick, const std::atomic<uint64_t>& finished_tick,
           const std::atomic<uint64_t>* refused_tick = nullptr);
void Stop(const std::atomic<uint64_t>& open_tick);
// The finished tick Start was given, also with KYTY_GPU_LAST=0; or null.
[[nodiscard]] const std::atomic<uint64_t>* FinishedTick() noexcept;

constexpr size_t   MaxLines    = 6;  // Of "gpu-last: ".
constexpr size_t   MoreLines   = 40; // Of "gpu-last-more: ", and one that counts what was left out.
constexpr size_t   MaxChars    = 150;
constexpr uint64_t NewPipeline = 10'000'000'000; // ns: shaders are new for so long after their first use.
// The report, one string a line. For tests: Report itself takes no memory.
[[nodiscard]] std::vector<std::string> Describe(uint64_t finished, uint64_t submitted, uint64_t now_ns);
// Prints it, once in a run, from storage that is always there. Called where a lost device is reported.
void Report() noexcept;

} // namespace Libs::Graphics::LastWork

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_LASTWORK_H_
