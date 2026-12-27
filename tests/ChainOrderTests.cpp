// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Order between draws that read memory and compute dispatches that write it (src/graphics/host_gpu/renderer/chainOrder.h).
// Plays every sequence of a few packets through the engine's own barrier code (chainOrder/engine.h), notes the Vulkan
// calls it makes, and judges them by Vulkan's rules for pipeline barriers. No graphics card.
//
//   chain_order_tests             all checks
//   chain_order_tests --settings  the same for the switches of the environment (KYTY_COMPUTE_CHAIN=0, an empty
//                                 KYTY_GLOBAL_BARRIER_LITE, ...) instead of the launcher's: which sequences change is printed
//                                 but not checked then, only that no write stays unordered
//   chain_order_tests --streams   only prints a checksum of the calls of all sequences with KYTY_CHAIN_FLUSH_ORDER=0
//   chain_order_tests --show GPrw what one sequence records, with and without
#include "chainOrder/engine.h"

#include <set>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace {

using namespace Libs::Graphics;
using Stage  = vk::PipelineStageFlagBits2;
using Stages = vk::PipelineStageFlags2;
using Mask   = vk::AccessFlags2;
using Bit    = vk::AccessFlagBits2;

int  g_failed       = 0;
bool g_any_settings = false;

void Check(bool condition, const std::string& text) {
	if (!condition) {
		g_failed++;
		std::printf("FAILED: %s\n", text.c_str());
	}
}

// ---- What a sequence recorded
struct Dependency {
	Stages    src, dst;
	Mask      src_access, dst_access;
	VkImage   image  = VK_NULL_HANDLE; // Its accesses are of this image only ...
	VkBuffer  buffer = VK_NULL_HANDLE; // ... or this buffer; the wait holds for all commands either way.
	bool      operator==(const Dependency&) const = default;
};
struct Event {
	enum Kind { Barrier, Draw, Convert, Dispatched, Submit } kind = Barrier;
	uint32_t                packet = 0;
	const char*             name   = ""; // Of a barrier: what the engine calls it in its statistics.
	std::vector<Dependency> dependencies {};
	bool                    operator==(const Event& other) const {
		return kind == other.kind && packet == other.packet && std::strcmp(name, other.name) == 0 &&
		       dependencies == other.dependencies;
	}
};
std::vector<Event> g_events;
const char*        g_barrier_name = "unnamed";
uint32_t           g_bound        = 0;

Stages Wide(vk::PipelineStageFlags stages) {
	return Stages(static_cast<VkPipelineStageFlags2>(static_cast<VkPipelineStageFlags>(stages)));
}
Mask WideAccess(VkAccessFlags access) { return Mask(static_cast<VkAccessFlags2>(access)); }

void AddBarrier(std::vector<Dependency> dependencies) {
	g_events.push_back({Event::Barrier, 0, g_barrier_name, std::move(dependencies)});
	g_barrier_name = "unnamed";
}
void VKAPI_CALL CmdPipelineBarrier(VkCommandBuffer, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags,
                                   uint32_t memory_count, const VkMemoryBarrier* memory, uint32_t buffer_count,
                                   const VkBufferMemoryBarrier* buffers, uint32_t image_count,
                                   const VkImageMemoryBarrier* images) {
	const auto              from = Wide(vk::PipelineStageFlags(src)), to = Wide(vk::PipelineStageFlags(dst));
	std::vector<Dependency> list;
	for (uint32_t i = 0; i < memory_count; i++) {
		list.push_back({from, to, WideAccess(memory[i].srcAccessMask), WideAccess(memory[i].dstAccessMask)});
	}
	for (uint32_t i = 0; i < buffer_count; i++) {
		list.push_back({from, to, WideAccess(buffers[i].srcAccessMask), WideAccess(buffers[i].dstAccessMask),
		                VK_NULL_HANDLE, buffers[i].buffer});
	}
	for (uint32_t i = 0; i < image_count; i++) {
		list.push_back({from, to, WideAccess(images[i].srcAccessMask), WideAccess(images[i].dstAccessMask), images[i].image});
	}
	AddBarrier(std::move(list));
}
void VKAPI_CALL CmdPipelineBarrier2(VkCommandBuffer, const VkDependencyInfo* info) {
	std::vector<Dependency> list;
	for (uint32_t i = 0; i < info->memoryBarrierCount; i++) {
		const auto& b = info->pMemoryBarriers[i];
		list.push_back({Stages(b.srcStageMask), Stages(b.dstStageMask), Mask(b.srcAccessMask), Mask(b.dstAccessMask)});
	}
	for (uint32_t i = 0; i < info->bufferMemoryBarrierCount; i++) {
		const auto& b = info->pBufferMemoryBarriers[i];
		list.push_back({Stages(b.srcStageMask), Stages(b.dstStageMask), Mask(b.srcAccessMask), Mask(b.dstAccessMask),
		                VK_NULL_HANDLE, b.buffer});
	}
	for (uint32_t i = 0; i < info->imageMemoryBarrierCount; i++) {
		const auto& b = info->pImageMemoryBarriers[i];
		list.push_back({Stages(b.srcStageMask), Stages(b.dstStageMask), Mask(b.srcAccessMask), Mask(b.dstAccessMask), b.image});
	}
	AddBarrier(std::move(list));
}
void VKAPI_CALL     CmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline) {}
void VKAPI_CALL     CmdDispatch(VkCommandBuffer, uint32_t, uint32_t, uint32_t) { g_events.push_back({Event::Dispatched, g_bound}); }
void VKAPI_CALL     CmdDispatchIndirect(VkCommandBuffer, VkBuffer, VkDeviceSize) { g_events.push_back({Event::Dispatched, g_bound}); }
void VKAPI_CALL     CmdEndRendering(VkCommandBuffer) {}
VkResult VKAPI_CALL BeginCommandBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo*) { return VK_SUCCESS; }
VkResult VKAPI_CALL EndCommandBuffer(VkCommandBuffer) { return VK_SUCCESS; }

template <class Handle>
Handle Fake(uintptr_t value) {
	return Handle(reinterpret_cast<typename Handle::NativeType>(value));
}
struct NoteHost final: Host {
	vk::CommandBuffer NewCommandBuffer() override { return Fake<vk::CommandBuffer>(0x10); }
	void              Submit(vk::CommandBuffer) override { g_events.push_back({Event::Submit}); }
	void              BeginPass(vk::CommandBuffer) override {}
	void              Draw(vk::CommandBuffer, uint32_t packet) override { g_events.push_back({Event::Draw, packet}); }
	void              Bind(vk::CommandBuffer, uint32_t packet) override { g_bound = packet; }
	void              Convert(vk::CommandBuffer, uint32_t packet) override { g_events.push_back({Event::Convert, packet}); }
	void              Barrier(const char* name) override { g_barrier_name = name; }
	vk::Buffer        Records() override { return Fake<vk::Buffer>(0x20); }
	vk::Buffer        Arguments() override { return Fake<vk::Buffer>(0x30); }
	vk::Buffer        GlobalDataShare() override { return Fake<vk::Buffer>(0x60); }
	vk::Pipeline      Pipeline(uint32_t) override { return Fake<vk::Pipeline>(0x40); }
};

// ---- Packets
constexpr uint64_t B = 0x100000, C = 0x200000, Arguments = 0x700000, WrittenArguments = 0x710000, Size = 0x1000;
constexpr uint32_t CsPartialFlush = 0x07, PsPartialFlush = 0x10;
const auto         g_image = reinterpret_cast<VkImage>(uintptr_t {0x50});

bool AsksForOrder(char packet) { return packet == 'F' || packet == 'P' || packet == 'E'; }

Dispatch What(char packet) {
	Dispatch d;
	d.arguments = Arguments;
	switch (packet) {
		case 'r': break;                                           // writes nothing
		case 'i': d.indirect = true; break;                        // the same, group counts from a buffer
		case 't': d.indirect = d.thread_counts = true; break;      // the same, counts in threads
		case 'g': d.gds = true; break;                             // writes only the global data share
		case 'w': d.buffers = {{B, Size, true}}; break;            // writes B
		case 'x': d.buffers = {{B, Size, true}}; d.indirect = true; break;
		case 'T': d.buffers = {{B, Size, true}}; d.indirect = d.thread_counts = true; break;
		case 'u': d.shared_memory = true; break;                   // never joins a chain
		case 'M': d.writes_image = true; break;                    // writes the image
		case 'R': d.buffers = {{B, Size, false}}; break;           // reads B
		case 'c': d.buffers = {{C, Size, true}}; break;            // writes C
		case 'k': d.buffers = {{C, Size, true}}; d.indirect = d.thread_counts = true; break;
		case 'a': d.buffers = {{WrittenArguments, Size, true}}; break; // writes the arguments of o and p
		case 'o': d.indirect = true; d.arguments = WrittenArguments; break;
		case 'p': d.indirect = d.thread_counts = true; d.arguments = WrittenArguments; break;
		case 'n': d.indirect = d.thread_counts = d.raw_addresses = true; break; // writes somewhere, unknown where
		default: EXIT_IF(true);
	}
	return d;
}

std::vector<Event> Play(const std::string& sequence) {
	static NoteHost host;
	g_events.clear();
	Engine engine(host);
	engine.m_image = vk::Image(g_image);
	for (uint32_t i = 0; i < sequence.size(); i++) {
		switch (sequence[i]) {
			case 'G': engine.Draw(i); break;                  // reads all that a dispatch here writes: B and the image
			case 'F': engine.Flush(CsPartialFlush); break;
			case 'P': engine.Flush(PsPartialFlush); break;
			case 'E': engine.Wait(); break;                   // WAIT_REG_MEM, ACQUIRE_MEM, end-of-pipe events
			case 'S': engine.Submit(true); break;             // the engine starts another command buffer
			default: engine.Run(What(sequence[i]), i);
		}
	}
	engine.Submit(false);
	return std::move(g_events);
}

// ---- Vulkan's rules (chapter "Synchronization": execution and memory dependencies, chains)
constexpr auto GraphicsStages = Stage::eDrawIndirect | Stage::eVertexInput | Stage::eVertexShader |
                                Stage::eTessellationControlShader | Stage::eTessellationEvaluationShader |
                                Stage::eGeometryShader | Stage::eTaskShaderEXT | Stage::eMeshShaderEXT |
                                Stage::eEarlyFragmentTests | Stage::eFragmentShader | Stage::eLateFragmentTests |
                                Stage::eColorAttachmentOutput;
const std::vector<Stage> g_order[] = {
    {Stage::eDrawIndirect, Stage::eVertexInput, Stage::eVertexShader, Stage::eTessellationControlShader,
     Stage::eTessellationEvaluationShader, Stage::eGeometryShader, Stage::eEarlyFragmentTests, Stage::eFragmentShader,
     Stage::eLateFragmentTests, Stage::eColorAttachmentOutput},
    {Stage::eDrawIndirect, Stage::eTaskShaderEXT, Stage::eMeshShaderEXT, Stage::eEarlyFragmentTests},
    {Stage::eDrawIndirect, Stage::eComputeShader},
};
Stages Named(Stages stages) {
	if (stages & Stage::eAllCommands) {
		stages |= Stage::eAllGraphics | GraphicsStages | Stage::eComputeShader | Stage::eTransfer | Stage::eHost;
	}
	if (stages & Stage::eAllGraphics) {
		stages |= GraphicsStages;
	}
	return stages;
}
Stages WithEarlier(Stages stages) {
	stages = Named(stages);
	for (int again = 0; again < 2; again++) {
		for (const auto& order: g_order) {
			bool below = false;
			for (auto it = order.rbegin(); it != order.rend(); ++it) {
				below = below || (stages & *it);
				if (below) stages |= *it;
			}
		}
	}
	return stages;
}
Stages WithLater(Stages stages) {
	stages = Named(stages);
	for (int again = 0; again < 2; again++) {
		for (const auto& order: g_order) {
			bool above = false;
			for (const auto stage: order) {
				above = above || (stages & stage);
				if (above) stages |= stage;
			}
		}
	}
	return stages;
}
bool Covers(Mask mask, Bit access) {
	switch (access) {
		case Bit::eShaderRead: return static_cast<bool>(mask & (Bit::eShaderRead | Bit::eMemoryRead));
		case Bit::eShaderWrite: return static_cast<bool>(mask & (Bit::eShaderWrite | Bit::eMemoryWrite));
		default: return static_cast<bool>(mask & (access | Bit::eMemoryRead));
	}
}
struct Access {
	size_t   event = 0; // In the stream.
	uint32_t packet = 0;
	Stage    stage  = Stage::eComputeShader;
	Bit      kind   = Bit::eShaderRead;
	uint64_t address = 0; // 0: the image
	bool     draw    = false;
	[[nodiscard]] bool Writes() const { return kind == Bit::eShaderWrite; }
};
// Is `second` ordered after `first`: for a read before a write a wait is enough, after a write its result has to be
// made available and visible as well.
bool Ordered(const std::vector<Event>& events, const Access& first, const Access& second) {
	Stages reached;
	bool   available = false, visible = false;
	for (size_t i = first.event + 1; i < second.event; i++) {
		for (const auto& d: events[i].dependencies) {
			const bool chained = static_cast<bool>(reached & WithEarlier(d.src));
			if (!(WithEarlier(d.src) & first.stage) && !chained) {
				continue;
			}
			reached |= WithLater(d.dst);
			const bool here = d.buffer == VK_NULL_HANDLE && (d.image == VK_NULL_HANDLE || first.address == 0);
			available = available || (here && (Named(d.src) & first.stage) && Covers(d.src_access, first.kind));
			if (here && available && (Named(d.dst) & second.stage) && Covers(d.dst_access, second.kind)) {
				visible = true;
			}
		}
	}
	return (reached & second.stage) && (!first.Writes() || visible);
}
std::vector<Access> Accesses(const std::string& sequence, const std::vector<Event>& events) {
	std::vector<Access> list;
	for (size_t i = 0; i < events.size(); i++) {
		const auto& e = events[i];
		if (e.kind == Event::Draw) {
			for (const auto stage: {Stage::eVertexInput, Stage::eVertexShader, Stage::eMeshShaderEXT, Stage::eFragmentShader}) {
				const auto kind = stage == Stage::eVertexInput ? Bit::eVertexAttributeRead : Bit::eShaderRead;
				list.push_back({i, e.packet, stage, kind, B, true});
				list.push_back({i, e.packet, stage, kind, 0, true}); // (as an image, any stage but the first)
			}
		} else if (e.kind == Event::Convert) {
			list.push_back({i, e.packet, Stage::eComputeShader, Bit::eShaderRead, What(sequence[e.packet]).arguments});
		} else if (e.kind == Event::Dispatched) {
			const auto what = What(sequence[e.packet]);
			for (const auto& range: what.buffers) {
				list.push_back({i, e.packet, Stage::eComputeShader, range.write ? Bit::eShaderWrite : Bit::eShaderRead,
				                range.address});
			}
			if (what.writes_image) {
				list.push_back({i, e.packet, Stage::eComputeShader, Bit::eShaderWrite, 0});
			}
			if (what.indirect && !what.thread_counts) {
				list.push_back({i, e.packet, Stage::eDrawIndirect, Bit::eIndirectCommandRead, what.arguments});
			}
		}
	}
	return list;
}
struct Verdict {
	bool draws    = true; // Every write of a dispatch is ordered after what draws before it read ...
	bool compute  = true; // ... and every other pair of accesses to the same memory ...
	             // ... where the game put a flush, wait or end-of-pipe event between the two packets.
};
Verdict Judge(const std::string& sequence, const std::vector<Event>& events) {
	Verdict    verdict;
	const auto list = Accesses(sequence, events);
	for (size_t a = 0; a < list.size(); a++) {
		for (size_t b = a + 1; b < list.size(); b++) {
			const auto &first = list[a], &second = list[b];
			if (first.address != second.address || (!first.Writes() && !second.Writes())) {
				continue;
			}
			// A deferred dispatch is recorded later than its packet: the packets' order counts.
			const auto low = std::min(first.packet, second.packet), high = std::max(first.packet, second.packet);
			if (std::none_of(sequence.begin() + low, sequence.begin() + high, AsksForOrder)) {
				continue;
			}
			const bool ordered = first.packet <= second.packet && Ordered(events, first, second);
			bool&      result  = first.draw && second.Writes() ? verdict.draws : verdict.compute;
			result             = result && ordered;
		}
	}
	return verdict;
}

// ---- Checks
constexpr const char* AddedName = "dispatch write-hazard in chain";

// `now` is `before` with write-hazard barriers added inside a chain and nothing else changed.
bool OnlyAdds(const std::vector<Event>& before, const std::vector<Event>& now, size_t& added) {
	size_t at = 0;
	for (const auto& e: now) {
		if (e.kind == Event::Barrier && std::strcmp(e.name, AddedName) == 0) {
			added++;
		} else if (at == before.size() || !(before[at++] == e)) {
			return false;
		}
	}
	return at == before.size();
}
template <class Each>
void ForAll(const std::string& packets, size_t longest, Each&& each) {
	for (size_t length = 1; length <= longest; length++) {
		std::vector<size_t> digits(length, 0);
		std::string         sequence(length, packets[0]);
		for (;;) {
			each(sequence);
			size_t i = length;
			while (i > 0 && ++digits[i - 1] == packets.size()) {
				digits[--i] = 0;
				sequence[i] = packets[0];
			}
			if (i == 0) {
				break;
			}
			sequence[i - 1] = packets[digits[i - 1]];
		}
	}
}
std::string List(const std::set<std::string>& names) {
	std::string text;
	for (const auto& name: names) {
		text += (text.empty() ? "" : " ") + name;
	}
	return text;
}

// Every sequence of `packets`: the old rule and the new one side by side.
void CompareRules(const char* title, const std::string& packets, size_t longest, const std::set<std::string>& expected_minimal) {
	std::map<size_t, std::array<size_t, 4>> by_length; // sequences, unordered before, changed, unordered now
	std::set<std::string>                   changed, minimal;
	size_t                                  added = 0, not_only_added = 0, needless = 0, compute_wrong = 0, short_changes = 0;
	ForAll(packets, longest, [&](const std::string& s) {
		g_flush_order    = false;
		const auto before = Play(s);
		g_flush_order    = true;
		const auto now   = Play(s);
		const auto old   = Judge(s, before);
		const auto fixed = Judge(s, now);
		size_t     here  = 0;
		if (!OnlyAdds(before, now, here)) {
			not_only_added++;
		}
		auto& counts = by_length[s.size()];
		counts[0]++;
		counts[1] += old.draws ? 0 : 1;
		counts[2] += here != 0 ? 1 : 0;
		counts[3] += fixed.draws ? 0 : 1;
		added += here;
		needless += old.draws && here != 0 ? 1 : 0;
		short_changes += !old.draws && here == 0 ? 1 : 0;
		compute_wrong += (old.compute ? 0 : 1) + (fixed.compute ? 0 : 1);
		if (here != 0) {
			changed.insert(s);
			bool smaller = false; // Does it hold a shorter changed sequence (some packets left out)?
			for (size_t i = 0; i < s.size() && !smaller; i++) {
				auto part = s;
				part.erase(i, 1);
				smaller = changed.contains(part);
			}
			if (!smaller) {
				minimal.insert(s);
			}
		}
	});
	std::printf("%s (packets %s)\n", title, packets.c_str());
	size_t unordered_before = 0, unordered_now = 0;
	for (const auto& [length, c]: by_length) {
		std::printf("  length %zu: %zu sequences, a write not ordered after a draw's read: %zu before, %zu now; changed: %zu\n",
		            length, c[0], c[1], c[3], c[2]);
		unordered_before += c[1];
		unordered_now += c[3];
	}
	std::printf("  changed in all: %zu, barriers added: %zu; the shortest of them: %s\n", changed.size(), added,
	            List(minimal).c_str());
	const std::string name = title;
	Check(unordered_now == 0, name + ": a write is still not ordered after a draw's read");
	std::printf("  changed although the old rule was safe: %zu\n", needless);
	Check(needless == 0 || g_any_settings, name + ": a barrier was added where the old rule was safe");
	Check(short_changes == 0, name + ": an unsafe sequence is not changed");
	Check(not_only_added == 0, name + ": something else than an added barrier changed");
	Check(compute_wrong == 0, name + ": dispatches are not ordered among themselves");
	if (g_any_settings) {
		return;
	}
	Check(minimal == expected_minimal, name + ": the changed sequences are not the expected ones and their extensions");
	Check(unordered_before != 0, name + ": the old rule shows no fault, so this test proves nothing");
}

// The same three checks on longer sequences, made by a fixed rule so that every run plays the same ones.
void LongSequences(size_t count) {
	const std::string packets = "GGFPErrriwwxtTuSMg";
	uint32_t          state = 1;
	size_t            unsafe = 0, changed = 0, wrong = 0, not_only_added = 0, missed = 0;
	std::string       first;
	const auto        check = [&](const std::string& s) {
		g_flush_order    = false;
		const auto before = Play(s);
		g_flush_order    = true;
		const auto now = Play(s);
		size_t     here = 0;
		if (!OnlyAdds(before, now, here)) {
			not_only_added++;
			first = first.empty() ? s : first;
		}
		const bool safe = Judge(s, before).draws;
		unsafe += safe ? 0 : 1;
		changed += here != 0 ? 1 : 0;
		missed += safe != (here == 0) ? 1 : 0;
		wrong += Judge(s, now).draws ? 0 : 1;
	};
	for (const char* s: {"GPrwFc", "GPrwFcFw", "GSFSrSw", "GPrwGPrw"}) {
		check(s);
	}
	for (size_t i = 0; i < count; i++) {
		std::string s;
		for (size_t length = 6 + i % 9; s.size() < length;) {
			state = state * 1664525u + 1013904223u;
			s += packets[(state >> 16u) % packets.size()];
		}
		check(s);
	}
	std::printf("%zu longer sequences (6 to 14 packets): not ordered before: %zu, now: %zu; changed: %zu\n", count + 4, unsafe, wrong,
	            changed);
	Check(wrong == 0, "longer sequences: a write is still not ordered after a draw's read");
	Check(not_only_added == 0, "longer sequences: something else than an added barrier changed, first in " + first);
	Check(missed == 0 || g_any_settings, "longer sequences: the changed ones are not the unsafe ones");
}

size_t Barriers(const std::vector<Event>& events, const char* name = nullptr) {
	return static_cast<size_t>(std::count_if(events.begin(), events.end(), [&](const Event& e) {
		return e.kind == Event::Barrier && (name == nullptr || std::strcmp(e.name, name) == 0);
	}));
}

// KYTY_THREADCOUNT_FENCE: flushes inside a chain that a thread-count dispatch began can be left out; nothing loses its order.
void ThreadCountFence(const std::string& packets, size_t longest) {
	size_t                sequences = 0, fewer = 0, saved = 0, wrong = 0, more = 0, extra = 0, no_thread_counts = 0;
	std::set<std::string> first;
	g_flush_order = true;
	ForAll(packets, longest, [&](const std::string& s) {
		g_tc_fence       = false;
		const auto before = Play(s);
		g_tc_fence       = true;
		const auto now   = Play(s);
		const auto old = Judge(s, before), fenced = Judge(s, now);
		sequences++;
		wrong += old.draws && old.compute && fenced.draws && fenced.compute ? 0 : 1;
		const auto a = Barriers(before), b = Barriers(now);
		more += b > a ? 1 : 0;
		extra += b > a ? b - a : 0;
		if (b < a) {
			fewer++;
			saved += a - b;
			no_thread_counts += s.find_first_of("tTkpn") == std::string::npos ? 1 : 0;
			if (first.size() < 6) {
				first.insert(s);
			}
		}
		if (s.find_first_of("tTkpn") == std::string::npos && before != now) {
			no_thread_counts++;
		}
	});
	g_tc_fence = false;
	std::printf("thread-count chains fenced (packets %s, up to %zu): %zu sequences, %zu with fewer barriers (%zu saved), "
	            "%zu with more (%zu: the flush left out is needed after all, later), not ordered: %zu; the first with fewer: %s\n",
	            packets.c_str(), longest, sequences, fewer, saved, more, extra, wrong, List(first).c_str());
	Check(wrong == 0, "thread-count fence: accesses the game put in order are not");
	if (g_any_settings) {
		return;
	}
	Check(saved > extra, "thread-count fence: nothing is saved");
	g_tc_fence = true;
	Check(Barriers(Play("tFt"), "compute-chain flush") == 1, "thread-count fence: the flush in tFt is not left out");
	g_tc_fence = false;
	Check(Barriers(Play("tFt"), "compute-chain flush") == 2, "without the thread-count fence the flush in tFt is recorded");
	Check(no_thread_counts == 0, "thread-count fence: a chain without thread counts changed");
}

// The barrier before a thread-count pass is the write-hazard barrier or more: the same or wider masks, for all memory.
void ThreadCountCoverage() {
	const auto pass = Play("t"), write = Play("w");
	const auto first = [](const std::vector<Event>& events) {
		return events[0].kind == Event::Barrier && events[0].dependencies.size() == 1 ? events[0].dependencies[0] : Dependency {};
	};
	const auto a = first(pass), b = first(write);
	Check(std::strcmp(pass[0].name, "dispatch thread-count pass") == 0 && std::strcmp(write[0].name, "dispatch write-hazard") == 0,
	      "thread-count pass: not the barriers this check is about");
	Check(a.buffer == VK_NULL_HANDLE && a.image == VK_NULL_HANDLE, "thread-count pass: its barrier is not for all memory");
	Check(!(Named(b.src) & ~Named(a.src)) && !(Named(b.dst) & ~Named(a.dst)), "thread-count pass: its barrier leaves a stage out");
	const auto writes = b.src_access & (Bit::eShaderWrite | Bit::eTransferWrite | Bit::eColorAttachmentWrite |
	                                    Bit::eDepthStencilAttachmentWrite | Bit::eHostWrite | Bit::eMemoryWrite);
	Check((a.src_access & Bit::eMemoryWrite) || !(writes & ~a.src_access), "thread-count pass: its barrier leaves a write out");
	Check(!(b.dst_access & ~a.dst_access), "thread-count pass: its barrier leaves an access out");
}

void Print(const std::string& sequence, const std::vector<Event>& events) {
	for (const auto& e: events) {
		const char letter = e.packet < sequence.size() ? sequence[e.packet] : '?';
		switch (e.kind) {
			case Event::Draw: std::printf("    draw (%c%u)\n", letter, e.packet); break;
			case Event::Convert: std::printf("    thread-count pass (%c%u)\n", letter, e.packet); break;
			case Event::Dispatched: std::printf("    dispatch (%c%u)\n", letter, e.packet); break;
			case Event::Submit: std::printf("    submit\n"); break;
			case Event::Barrier:
				for (const auto& d: e.dependencies) {
					std::printf("    barrier \"%s\" %s -> %s\n", e.name, vk::to_string(d.src).c_str(), vk::to_string(d.dst).c_str());
				}
		}
	}
	const auto verdict = Judge(sequence, events);
	std::printf("  draws' reads before writes: %s, dispatches among themselves: %s\n", verdict.draws ? "ordered" : "NOT ORDERED",
	            verdict.compute ? "ordered" : "NOT ORDERED");
}

} // namespace

int main(int argc, char** argv) {
	auto& d                  = VULKAN_HPP_DEFAULT_DISPATCHER;
	d.vkCmdPipelineBarrier   = CmdPipelineBarrier;
	d.vkCmdPipelineBarrier2  = CmdPipelineBarrier2;
	d.vkCmdBindPipeline      = CmdBindPipeline;
	d.vkCmdDispatch          = CmdDispatch;
	d.vkCmdDispatchIndirect  = CmdDispatchIndirect;
	d.vkCmdEndRendering      = CmdEndRendering;
	d.vkBeginCommandBuffer   = BeginCommandBuffer;
	d.vkEndCommandBuffer     = EndCommandBuffer;
	const std::string mode   = argc > 1 ? argv[1] : "";
	const std::string all    = "GFPritgwxEuSTMRckaopn";
	if (mode == "--show" && argc > 2) {
		for (const bool on: {false, true}) {
			g_flush_order = on;
			std::printf("%s, KYTY_CHAIN_FLUSH_ORDER=%d\n", argv[2], on ? 1 : 0);
			Print(argv[2], Play(argv[2]));
		}
		return 0;
	}
	if (mode == "--streams") {
		uint64_t   sum = 14695981039346656037ull, sequences = 0;
		const auto add = [&](uint64_t value) { sum = (sum ^ value) * 1099511628211ull; };
		g_flush_order  = false;
		const auto each = [&](const std::string& s) {
			sequences++;
			for (const auto& e: Play(s)) {
				add(e.kind);
				add(e.packet);
				for (const char* c = e.name; *c != '\0'; c++) add(static_cast<uint8_t>(*c));
				for (const auto& b: e.dependencies) {
					for (const uint64_t v: {static_cast<VkFlags64>(b.src), static_cast<VkFlags64>(b.dst), static_cast<VkFlags64>(b.src_access),
					                        static_cast<VkFlags64>(b.dst_access)}) add(v);
				}
			}
		};
		ForAll("GFPritgwx", 5, each);
		ForAll(all, 4, each);
		std::printf("%llu sequences, checksum %016llx\n", static_cast<unsigned long long>(sequences), static_cast<unsigned long long>(sum));
		return 0;
	}
	g_any_settings = mode == "--settings";
	// The packets and lengths of the model that found the fault.
	CompareRules("up to 5 packets", "GFPritgwx", 5, {"GFrw", "GPrw"});
	// Waits and end-of-pipe events (E) had the same fault; also with another command buffer begun in between (S), images (M),
	// dispatches that never join a chain (u) and thread-count dispatches that write (T).
	CompareRules("more kinds of packets", "GFPEriwxtTuSM", 5, {"GFrw", "GPrw", "GErw", "GFrM", "GPrM", "GErM"});
	LongSequences(20000);
	if (!g_any_settings) {
		ThreadCountCoverage();
	}
	ThreadCountFence("GFPtTkwcRapon", 5);
	Check(CHAIN_ORDER_KNOWN != 0, "the engine has no KYTY_CHAIN_FLUSH_ORDER");
	std::printf(g_failed == 0 ? "chain order: all checks passed\n" : "chain order: %d checks failed\n", g_failed);
	return g_failed == 0 ? 0 : 1;
}
