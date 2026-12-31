// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FRAMECENSUS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FRAMECENSUS_H_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

// With KYTY_GT_WHERE: what is a frame made of? Once in each 30 seconds of gtWhere.cpp the engine writes down every draw and every compute
// step of one whole frame, and the thread that prints makes up to four lines of them, last in its block. KYTY_GT_FRAME=0: never. A frame
// begins behind one flip and ends with the next. It is one from the second half of the 30 seconds, and one that has at least 9 of 10
// of the usual draws itself (after 25 seconds without such a frame: any). Usual is the mean of the first half: where heavy and light frames take turns, it is a heavy one. ufc6/lab/tools/framewhat.py makes a table of the lines.
//
// All four together are kept to about 1,200 letters: the launcher sends them with its report, which has little room. Shaders have the first 7 of the 16
// digits of their number: enough to tell them apart, and the report's check for private things takes longer ones for text now and then.
// gt-frame: the whole frame
//   draws=a/b steps=a/b   draws and compute steps. a: written down here, b: what the engine's own counters say for the same frame ("draws=" and
//             "disp=" of gt-where are their means). a and b differ: something is missing here (there is room for 8,192 of each), do not trust the rest.
//   passes=   draws in a row to the same targets are one pass. Without a color target (shadow, depth) a compute step between them ends it, and a draw that
//             clears the target begins a new one: a game can use one target for its lights in turn, with a filter behind each.
//   indices=  indices (vertices, where a draw has no index buffer), times the copies. From 10,000 on in thousands: 5448k.
//   indirect= draws whose numbers the card makes (after its own culling, say). The engine does not know them: each counts as 1 index and 1 copy in indices=,
//             instanced=, crowd= and the kinds, far too few. With many of them those numbers are a lower bound and no more.
//   instanced=a/b  draws with more than one copy, and their copies.
//   vertex=   different vertex buffers, by address. pipes= different pipelines of draws. targets= different pictures (views) drawn to.
//   shadow= .. none=   the kinds of draw, each maps/passes/draws/indices; a kind without a draw is not there. The kind is a rule and no knowledge of the game:
//     shadow  no color target, and the viewport or the depth target is a square.    depth   no color target, any other: a depth pass of the picture.
//     screen  3 or 4 vertices, one copy: a full-screen step. (Or a single picture of the menu: that cannot be told apart.)
//     scene   with a depth or stencil test.     flat, ui   without one: flat in front of the frame's last scene draw, ui behind it.
//     none    no target at all.
//     maps: different targets of that kind; without a color target each viewport in it is one of its own, so that the maps of an atlas count each,
//           and a draw that clears it begins another map. A LOWER BOUND: a target that is used again without the engine seeing it cleared counts once.
//           The truth is between maps and passes, as long as no map is drawn in two goes.
//   crowd=a/b/c   draws and copies with a vertex shader that is known as the crowd's (crowd.h). c: those of the draws that are kind shadow.
// gt-frame-passes: the kinds again, by the targets' size, most draws first, each maps/passes/draws.
//   8192x8192:1024x1024   a depth target, and the viewport in it where that is smaller.    1920x1080x5   five color targets.
//   rest=a/b  sizes that had no room in the line, and their draws.
// gt-frame-shaders: kinds= how many different pairs of shaders the draws had. Then the ones with the most draws, kind-vertex-pixel=draws, or =draws/copies where
//   these are more (no pixel shader: only the vertex shader's number). rest=a/b  pairs without room, and their draws.
// gt-frame-steps: kinds= how many different compute shaders. groups= thread groups of all steps whose number the game says. Then the ones with the most steps,
//   shader=steps/indirect/groups: indirect: steps whose groups the card counts, they are not in groups. rest=a/b as above.
//
// Cost: a draw asks one flag that is false but for one frame in 30 seconds. In that frame it copies some 150 bytes; sorting and printing are the
// other thread's. A draw of a worker is kept back with its counts (ForkDrawCounts) until it stands, so it is here once, like in "draws=".
namespace Libs::Graphics::FrameCensus {

// (Read by the graphics thread and its workers for every draw. Changed at a flip only, when no worker has work.)
inline constinit std::atomic<bool> g_taking {false};
[[nodiscard]] inline bool          Taking() noexcept { return g_taking.load(std::memory_order_relaxed); }

struct Draw {
	uint64_t vertex = 0, pixel = 0; // Shaders, 0: none.
	uint64_t pipeline = 0;
	uint64_t depth    = 0; // The view, 0: none.
	uint64_t index    = 0; // Where the game has the indices, 0: none.
	uint32_t indices = 0, instances = 1;
	uint32_t width = 0, height = 0;                                // Of the targets.
	uint32_t view_x = 0, view_y = 0, view_width = 0, view_height = 0; // The first viewport.
	uint32_t names  = 0;                                           // Set by List: where its names begin.
	uint32_t steps  = 0;                                           // Set by Frame: the compute steps in front of it.
	uint8_t  colors = 0, buffers = 0;                              // How many names it has.
	bool     tested = false, indirect = false; // indirect: the card makes its numbers, `indices` and `instances` are 1.
	bool     clear  = false;                    // The depth target is cleared for it.
};
struct Step {
	uint64_t shader = 0, groups = 0;
	bool     indirect = false;
};

// Draws in their order, each with its names: the views of its color targets, then the addresses of its vertex buffers.
class List {
public:
	void Add(Draw draw, std::span<const uint64_t> colors, std::span<const uint64_t> buffers) {
		draw.names   = static_cast<uint32_t>(m_names.size());
		draw.colors  = static_cast<uint8_t>(colors.size());
		draw.buffers = static_cast<uint8_t>(buffers.size());
		m_names.insert(m_names.end(), colors.begin(), colors.end());
		m_names.insert(m_names.end(), buffers.begin(), buffers.end());
		m_draws.push_back(draw);
	}
	void Append(const List& other, uint32_t steps = 0) {
		const auto from = static_cast<uint32_t>(m_names.size());
		m_names.insert(m_names.end(), other.m_names.begin(), other.m_names.end());
		for (auto draw: other.m_draws) {
			draw.names += from;
			draw.steps = steps;
			m_draws.push_back(draw);
		}
	}
	// Only the first `draws` stay.
	void Cut(size_t draws) noexcept {
		if (draws < m_draws.size()) {
			m_names.erase(m_names.begin() + static_cast<std::ptrdiff_t>(m_draws[draws].names), m_names.end());
			m_draws.erase(m_draws.begin() + static_cast<std::ptrdiff_t>(draws), m_draws.end());
		}
	}
	// Room for so much, already touched, so that nobody has to wait for memory later.
	void Room(size_t draws, size_t names) {
		m_draws.resize(draws);
		m_names.resize(names);
		m_draws.clear();
		m_names.clear();
	}
	[[nodiscard]] bool Fits(size_t draws, size_t names) const noexcept {
		return m_draws.size() + draws <= m_draws.capacity() && m_names.size() + names <= m_names.capacity();
	}
	[[nodiscard]] bool                      Empty() const noexcept { return m_draws.empty(); }
	[[nodiscard]] const std::vector<Draw>&  Draws() const noexcept { return m_draws; }
	[[nodiscard]] size_t                    Names() const noexcept { return m_names.size(); }
	[[nodiscard]] std::span<const uint64_t> Colors(const Draw& draw) const noexcept { return {m_names.data() + draw.names, draw.colors}; }
	[[nodiscard]] std::span<const uint64_t> Buffers(const Draw& draw) const noexcept { return {m_names.data() + draw.names + draw.colors, draw.buffers}; }

private:
	std::vector<Draw>     m_draws;
	std::vector<uint64_t> m_names;
};

// One frame. It never asks for memory while it is filled: what has no room is only counted. (A worker's own list does, a few times in its first frame.)
struct Frame {
	static constexpr size_t MostDraws = 8192, MostNames = 65536, MostSteps = 8192;

	List              list;
	std::vector<Step> steps;
	uint64_t          lost = 0;
	uint64_t          all_draws = 0, all_steps = 0; // By the engine's counters.

	void Room() {
		list.Room(MostDraws, MostNames);
		steps.resize(MostSteps);
		steps.clear();
	}
	void Clear() noexcept {
		list.Cut(0);
		steps.clear();
		lost = all_draws = all_steps = 0;
	}
	void Add(Draw draw, std::span<const uint64_t> colors, std::span<const uint64_t> buffers) {
		if (list.Fits(1, colors.size() + buffers.size())) [[likely]] {
			draw.steps = static_cast<uint32_t>(steps.size());
			list.Add(draw, colors, buffers);
		} else {
			lost++;
		}
	}
	// The draws of a worker, now that they stand. (All workers' draws stand before a compute step is made.)
	void Append(const List& draws) {
		if (list.Fits(draws.Draws().size(), draws.Names())) [[likely]] {
			list.Append(draws, static_cast<uint32_t>(steps.size()));
		} else {
			lost += draws.Draws().size();
		}
	}
	void Add(const Step& step) {
		if (steps.size() < steps.capacity()) [[likely]] {
			steps.push_back(step);
		} else {
			lost++;
		}
	}
};

// Whose turn it is. The thread that prints asks for a frame, the graphics thread takes the next one that will do, the other reads it.
// How many draws a frame has is only known at its end. So one is begun behind a frame that would have done, and one that ends too light is dropped and the
// next one written down instead, at most `Tries` for each question: behind them only TakeAny helps.
class Census {
public:
	static constexpr uint32_t Tries = 8;

	// ---- The thread that prints. `least`: draws that the frame has to have. False: a frame is still on its way, or not read yet.
	bool Want(uint64_t least) {
		if (m_state.load(std::memory_order_acquire) != Idle) {
			return false;
		}
		if (m_frame.steps.capacity() == 0) {
			m_frame.Room();
		}
		m_least.store(least, std::memory_order_relaxed);
		m_any.store(false, std::memory_order_relaxed);
		m_asked.fetch_add(1, std::memory_order_relaxed);
		m_state.store(Wanted, std::memory_order_release);
		return true;
	}
	void TakeAny() noexcept { m_any.store(true, std::memory_order_relaxed); }
	// Not any more, if it has not begun.
	void Cancel() noexcept {
		auto wanted = Wanted;
		m_state.compare_exchange_strong(wanted, Idle, std::memory_order_acq_rel);
	}
	// The finished frame, once.
	template <class Read>
	bool Take(Read&& read) {
		if (m_state.load(std::memory_order_acquire) != Taken) {
			return false;
		}
		read(static_cast<const Frame&>(m_frame));
		m_state.store(Idle, std::memory_order_release);
		return true;
	}

	// ---- The graphics thread. At each flip, where Busy(): the engine's counters of draws and steps as they are now.
	[[nodiscard]] bool Busy() const noexcept { return m_state.load(std::memory_order_relaxed) != Idle; }
	void               Flip(uint64_t draws, uint64_t steps) noexcept {
        const auto state = m_state.load(std::memory_order_acquire);
        if (state == Taking) {
            g_taking.store(false, std::memory_order_relaxed);
            m_frame.all_draws = draws - std::exchange(m_from, draws);
            m_frame.all_steps = steps - std::exchange(m_from_steps, steps);
            if (m_frame.all_draws < m_least.load(std::memory_order_relaxed) && !m_any.load(std::memory_order_relaxed)) {
                if (++m_dropped >= Tries) { // No more for this question, but the one that TakeAny lets through.
                    m_state.store(Wanted, std::memory_order_release);
                } else {
                    m_frame.Clear();
                    g_taking.store(true, std::memory_order_relaxed);
                }
                return;
            }
            m_state.store(Taken, std::memory_order_release);
        } else if (state == Wanted) {
            const auto asked = m_asked.load(std::memory_order_relaxed);
            const bool first = std::exchange(m_seen, asked) != asked; // (What the frame in front of it had is not known.)
            const auto from  = std::exchange(m_from, draws);
            m_from_steps     = steps;
            m_dropped        = first ? 0u : m_dropped;
            if (!m_any.load(std::memory_order_relaxed) && (first || m_dropped >= Tries || draws - from < m_least.load(std::memory_order_relaxed))) {
                return;
            }
            auto wanted = Wanted;
            if (m_state.compare_exchange_strong(wanted, Taking, std::memory_order_acq_rel)) {
                m_frame.Clear();
                g_taking.store(true, std::memory_order_relaxed);
            }
        }
	}
	// (While Taking().)
	[[nodiscard]] Frame& Now() noexcept { return m_frame; }
	// The end: nobody prints any more.
	void Reset() noexcept {
		g_taking.store(false, std::memory_order_relaxed);
		m_state.store(Idle, std::memory_order_release);
	}

private:
	enum State : uint32_t { Idle, Wanted, Taking, Taken };

	std::atomic<State>    m_state {Idle};
	std::atomic<bool>     m_any {false};
	std::atomic<uint64_t> m_least {0};
	std::atomic<uint32_t> m_asked {0}; // How often Want did.
	// The graphics thread's: the last question that it knows, how many frames in a row were too light, and the counters at the last flip.
	uint32_t m_seen = 0, m_dropped = 0;
	uint64_t m_from = 0, m_from_steps = 0;
	// Whose turn it is: the graphics thread's while Wanted and Taking, else the other's.
	Frame m_frame;
};
inline Census g_census;

// ---- The lines.
enum Kind : uint32_t { Shadow, Depth, Scene, Screen, Flat, Ui, None, Kinds };
inline constexpr std::array<const char*, Kinds> KindNames {"shadow", "depth", "scene", "screen", "flat", "ui", "none"};
// How many sizes of each kind have a place in the second line, and how many shaders in the others. (The launcher takes no line over 2,000 letters, MLINE in
// launch.c; FrameCensusTests.cpp tries the longest numbers.)
inline constexpr std::array<uint32_t, Kinds> KindSizes {5, 3, 3, 2, 1, 1, 0};
inline constexpr uint32_t                    TopShaders = 12, TopSteps = 14;

// As the lines have it: 9999, 10k.
[[nodiscard]] inline std::string Short(uint64_t n) { return n < 10'000u ? std::to_string(n) : std::to_string(n / 1000u + (n % 1000u >= 500u ? 1u : 0u)) + "k"; }

[[nodiscard]] inline Kind KindOf(const Draw& draw, bool behind_scene) noexcept {
	if (draw.colors == 0) {
		return draw.depth == 0 ? None : draw.width == draw.height || (draw.view_width != 0 && draw.view_width == draw.view_height) ? Shadow : Depth;
	}
	if ((draw.indices == 3 || draw.indices == 4) && draw.instances == 1 && !draw.indirect) {
		return Screen;
	}
	return draw.tested ? Scene : behind_scene ? Ui : Flat;
}

struct Sum {
	uint64_t maps = 0, passes = 0, draws = 0, indices = 0;

	[[nodiscard]] std::string Text() const { return std::to_string(maps) + "/" + std::to_string(passes) + "/" + std::to_string(draws); }
};

// `crowd(vertex shader)`: is it one of the crowd's? An empty frame has only the first line.
template <class IsCrowd>
[[nodiscard]] std::string Lines(const Frame& frame, IsCrowd&& crowd) {
	const auto& draws = frame.list.Draws();
	size_t      behind = 0; // Behind the last scene draw.
	for (size_t i = 0; i < draws.size(); i++) {
		behind = KindOf(draws[i], false) == Scene ? i + 1u : behind;
	}
	using Size = std::array<uint32_t, 5>; // Width, height, colors, and the viewport's where it says more.
	struct Pair {
		uint64_t draws = 0, instances = 0;
	};
	std::array<Sum, Kinds>                                                     kinds {};
	std::array<std::map<Size, Sum>, Kinds>                                     sizes;
	std::map<std::tuple<uint32_t, uint64_t, uint64_t>, Pair>                    shaders;
	std::unordered_set<uint64_t>                                               vertex, pipes, targets;
	std::map<std::tuple<uint32_t, std::vector<uint64_t>, uint64_t>, bool>       maps;
	std::vector<uint64_t>                                                      target, before;
	uint64_t passes = 0, indices = 0, indirect = 0, instanced = 0, copies = 0, crowd_draws = 0, crowd_copies = 0, crowd_shadow = 0;
	std::map<std::vector<uint64_t>, uint64_t> clears; // Of a target without colors, its viewport with it.
	bool     clear_before = false;
	uint32_t kind_before = Kinds, steps_before = 0;
	for (size_t i = 0; i < draws.size(); i++) {
		const auto& draw   = draws[i];
		const auto  kind   = KindOf(draw, i >= behind);
		const auto  colors = frame.list.Colors(draw);
		target.assign(colors.begin(), colors.end());
		target.push_back(draw.depth);
		Size size {draw.width, draw.height, draw.colors, 0, 0};
		if (draw.colors == 0) {
			target.insert(target.end(), {(uint64_t {draw.view_x} << 32u) | draw.view_y, (uint64_t {draw.view_width} << 32u) | draw.view_height});
			if (draw.view_width != 0 && (draw.view_width != draw.width || draw.view_height != draw.height)) {
				size[3] = draw.view_width;
				size[4] = draw.view_height;
			}
		}
		const auto all   = uint64_t {draw.indices} * draw.instances;
		// (Clears in a row are one: a state that stays on, or a clear of its own for the target's stencil.)
		const bool alone = draw.colors == 0 && draw.depth != 0;
		const bool other = target != before || (alone && draw.steps != steps_before);
		const bool clear = alone && draw.clear && (other || !clear_before);
		const bool pass  = other || clear;
		uint64_t   again = 0;
		if (alone) {
			auto& of = clears[target];
			again    = of += clear ? 1u : 0u;
		}
		const bool begin = pass || kind != kind_before; // (Of this kind: full-screen steps and others can take turns in one pass.)
		const bool map   = maps.try_emplace({kind, target, again}, true).second;
		for (auto* sum: {&kinds[kind], &sizes[kind][size]}) {
			sum->maps += map ? 1u : 0u;
			sum->passes += begin ? 1u : 0u;
			sum->draws++;
			sum->indices += all;
		}
		passes += pass ? 1u : 0u;
		indices += all;
		indirect += draw.indirect ? 1u : 0u;
		if (draw.instances > 1u) {
			instanced++;
			copies += draw.instances;
		}
		if (crowd(draw.vertex)) {
			crowd_draws++;
			crowd_copies += draw.instances;
			crowd_shadow += kind == Shadow ? 1u : 0u;
		}
		auto& pair = shaders[{kind, draw.vertex, draw.pixel}];
		pair.draws++;
		pair.instances += draw.instances;
		targets.insert(colors.begin(), colors.end());
		const auto buffers = frame.list.Buffers(draw);
		vertex.insert(buffers.begin(), buffers.end());
		pipes.insert(draw.pipeline);
		if (draw.depth != 0) {
			targets.insert(draw.depth);
		}
		before.swap(target);
		kind_before  = kind;
		steps_before = draw.steps;
		clear_before = draw.clear;
	}
	const auto number = [](uint64_t n) { return std::to_string(n); };
	const auto hash   = [](uint64_t n) {
		std::string text;
		for (uint32_t i = 0; i < 7; i++) { // The first digits.
			text += "0123456789abcdef"[(n >> (60u - 4u * i)) & 15u];
		}
		return text;
	};
	// The most first; of equals the one whose key is smaller, so that the same frame has the same line.
	const auto most = [](const auto& map, auto&& weight) {
		std::vector<typename std::remove_cvref_t<decltype(map)>::const_pointer> order;
		for (const auto& entry: map) {
			order.push_back(&entry);
		}
		std::ranges::stable_sort(order, [&weight](const auto* a, const auto* b) { return weight(a->second) > weight(b->second); });
		return order;
	};
	const auto rest = [&number](const auto& order, size_t from, auto&& weight) {
		uint64_t n = 0;
		for (size_t i = from; i < order.size(); i++) {
			n += weight(order[i]->second);
		}
		return from < order.size() ? " rest=" + number(order.size() - from) + "/" + number(n) : std::string {};
	};
	uint64_t groups = 0;
	struct Steps {
		uint64_t steps = 0, indirect = 0, groups = 0;
	};
	std::map<uint64_t, Steps> steps;
	for (const auto& step: frame.steps) {
		auto& of = steps[step.shader];
		of.steps++;
		of.indirect += step.indirect ? 1u : 0u;
		of.groups += step.indirect ? 0u : step.groups;
		groups += step.indirect ? 0u : step.groups;
	}
	std::string text = "gt-frame: draws=" + number(draws.size()) + "/" + number(frame.all_draws) + " steps=" + number(frame.steps.size()) + "/" + number(frame.all_steps) + " passes=" + number(passes) +
	                   " indices=" + Short(indices) + " indirect=" + number(indirect) + " instanced=" + number(instanced) + "/" + number(copies) + " vertex=" + number(vertex.size()) + " pipes=" + number(pipes.size()) +
	                   " targets=" + number(targets.size()) + " |";
	for (uint32_t kind = 0; kind < Kinds; kind++) {
		if (kinds[kind].draws != 0) {
			text += std::string(" ") + KindNames[kind] + "=" + kinds[kind].Text() + "/" + Short(kinds[kind].indices);
		}
	}
	text += std::string(draws.empty() ? "" : " |") + " crowd=" + number(crowd_draws) + "/" + number(crowd_copies) + "/" + number(crowd_shadow) + "\n";
	if (!draws.empty()) {
		const auto weight = [](const auto& sum) { return sum.draws; };
		text += "gt-frame-passes:";
		bool first = true;
		for (uint32_t kind = 0; kind < Kinds; kind++) {
			const auto order = most(sizes[kind], weight);
			if (order.empty()) {
				continue;
			}
			text += std::string(first ? " " : " | ") + KindNames[kind];
			first = false;
			for (size_t i = 0; i < order.size() && i < KindSizes[kind]; i++) {
				const auto& [size, sum] = *order[i];
				text += " " + number(size[0]) + "x" + number(size[1]) + (size[2] != 0 ? "x" + number(size[2]) : "") + (size[3] != 0 ? ":" + number(size[3]) + "x" + number(size[4]) : "") + "=" + sum.Text();
			}
			text += rest(order, KindSizes[kind], weight);
		}
		const auto order = most(shaders, weight);
		text += "\ngt-frame-shaders: kinds=" + number(order.size()) + " |";
		for (size_t i = 0; i < order.size() && i < TopShaders; i++) {
			const auto& [key, pair]           = *order[i];
			const auto& [kind, vertex, pixel] = key;
			text += std::string(" ") + KindNames[kind] + "-" + hash(vertex) + (pixel != 0 ? "-" + hash(pixel) : "") + "=" + number(pair.draws) + (pair.instances != pair.draws ? "/" + number(pair.instances) : "");
		}
		text += rest(order, TopShaders, weight) + "\n";
	}
	if (!frame.steps.empty()) {
		const auto weight = [](const Steps& of) { return of.steps; };
		const auto order  = most(steps, weight);
		text += "gt-frame-steps: kinds=" + number(order.size()) + " groups=" + Short(groups) + " |";
		for (size_t i = 0; i < order.size() && i < TopSteps; i++) {
			const auto& [shader, of] = *order[i];
			text += " " + hash(shader) + "=" + number(of.steps) + "/" + number(of.indirect) + "/" + Short(of.groups);
		}
		text += rest(order, TopSteps, weight) + "\n";
	}
	return text;
}

} // namespace Libs::Graphics::FrameCensus

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FRAMECENSUS_H_
