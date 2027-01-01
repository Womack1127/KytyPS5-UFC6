// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/host_gpu/cardMemory.h"

#include "common/switches.h"
#include "graphics/host_gpu/graphicContext.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <optional>
#include <stop_token>
#include <thread>
#include <unordered_map>
#include <utility>

namespace Libs::Graphics::CardMemory {

namespace {

Counters g_counters;
std::atomic<uint32_t>              g_card_types {0}; // one bit per memory type that is in one of CardHeaps
std::atomic<const GraphicContext*> g_graphics {nullptr};

bool OnCard(uint32_t memory_type) noexcept {
	return (g_card_types.load(std::memory_order_relaxed) >> memory_type & 1u) != 0;
}

void* Tag(Group group) noexcept {
	return reinterpret_cast<void*>(static_cast<uintptr_t>(group));
}

void Gone(VmaAllocator allocator, VmaAllocation allocation) noexcept {
	if (allocation == nullptr) {
		return;
	}
	VmaAllocationInfo info {};
	vmaGetAllocationInfo(allocator, allocation, &info);
	g_counters.Add(static_cast<Group>(reinterpret_cast<uintptr_t>(info.pUserData)), OnCard(info.memoryType),
	               -static_cast<int64_t>(info.size));
}

// The overlay's memory from the driver itself. These calls are rare: a lock is no cost here.
struct OverlayMemory {
	struct Entry {
		bool    on_card;
		int64_t bytes;
	};
	std::mutex                                mutex;
	std::unordered_map<VkDeviceMemory, Entry> entries;
	std::atomic<int64_t>                      on_card {0};
};
OverlayMemory g_overlay;

VKAPI_ATTR VkResult VKAPI_CALL AllocateOverlay(VkDevice device, const VkMemoryAllocateInfo* info,
                                               const VkAllocationCallbacks* callbacks, VkDeviceMemory* memory) {
	const auto result = VULKAN_HPP_DEFAULT_DISPATCHER.vkAllocateMemory(device, info, callbacks, memory);
	if (result == VK_SUCCESS) {
		const OverlayMemory::Entry entry {OnCard(info->memoryTypeIndex), static_cast<int64_t>(info->allocationSize)};
		{
			std::scoped_lock lock(g_overlay.mutex);
			g_overlay.entries.insert_or_assign(*memory, entry);
		}
		g_counters.Add(Group::Overlay, entry.on_card, entry.bytes);
		g_overlay.on_card.fetch_add(entry.on_card ? entry.bytes : 0, std::memory_order_relaxed);
	} else if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY) {
		Failed();
	}
	return result;
}

VKAPI_ATTR void VKAPI_CALL FreeOverlay(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks* callbacks) {
	if (memory != VK_NULL_HANDLE) {
		std::optional<OverlayMemory::Entry> entry;
		{
			std::scoped_lock lock(g_overlay.mutex);
			if (const auto found = g_overlay.entries.find(memory); found != g_overlay.entries.end()) {
				entry = found->second;
				g_overlay.entries.erase(found);
			}
		}
		if (entry) {
			g_counters.Add(Group::Overlay, entry->on_card, -entry->bytes);
			g_overlay.on_card.fetch_sub(entry->on_card ? entry->bytes : 0, std::memory_order_relaxed);
		}
	}
	VULKAN_HPP_DEFAULT_DISPATCHER.vkFreeMemory(device, memory, callbacks);
}

int64_t Interval() {
	static const int64_t seconds = IntervalOf(KYTY_GETENV("KYTY_CARD_MEMORY"));
	return seconds;
}

int64_t NowMs() noexcept {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::atomic<int64_t> g_start_ms {0};
std::atomic<int64_t> g_limit {0};

// What was given back since the start, and what the last line told of it. A lock, because the numbers belong together; it is
// taken at most once a frame, and nothing is taken behind it.
struct FreedTotals {
	std::mutex mutex;
	Freed      idle, kept;
	int64_t    told = 0;
};
FreedTotals                    g_freed;
std::atomic<EmptyIdleFunction> g_empty_idle {nullptr};
FailureRule                    g_failure_rule;
FailureRule                    g_rescue_rule; // of its own: a rescue takes no line from a failure

void Print(Why why, Snapshot snapshot) noexcept {
	try {
		if (snapshot.gives) {
			std::scoped_lock lock(g_freed.mutex);
			const auto       bytes = g_freed.idle.bytes + g_freed.kept.bytes;
			snapshot.freed_idle    = g_freed.idle;
			snapshot.freed_kept    = g_freed.kept;
			snapshot.freed_new     = bytes - std::exchange(g_freed.told, bytes);
		}
		std::printf("%s\n", Line(why, snapshot).c_str());
		std::fflush(stdout);
	} catch (const std::bad_alloc&) {
		// The PC's memory is full, too: what failed is still told by whoever asked.
	}
}

class Reporter {
public:
	void Run(const std::stop_token& stop) {
		using Clock          = std::chrono::steady_clock;
		const auto interval  = std::chrono::seconds(Interval());
		auto       next      = Clock::now() + interval;
		auto       may_early = Clock::now(); // the first moment for a "tight" line ahead of its time
		for (;;) {
			{
				std::unique_lock lock(m_mutex);
				m_wake.wait_until(lock, stop, next, [this] { return m_wanted; });
				m_wanted = false;
			}
			if (stop.stop_requested()) {
				return;
			}
			const auto now = Clock::now();
			if (now >= next) {
				m_asked.store(false, std::memory_order_relaxed);
			} else if (now < may_early) {
				continue;
			}
			const auto snapshot = Read();
			if (!snapshot.Tight() && now < next) {
				continue; // The cleanup was over the limit a moment ago, the card no longer is.
			}
			Print(snapshot.Tight() ? Why::Tight : Why::Now, snapshot);
			next = now + interval;
			if (snapshot.Tight()) {
				may_early = next;
			}
		}
	}
	// On the graphics thread: one exchange, and a lock and a wake-up once between two lines at most.
	void WantTight() {
		if (!m_running.load(std::memory_order_relaxed) || m_asked.exchange(true, std::memory_order_relaxed)) {
			return;
		}
		{
			std::scoped_lock lock(m_mutex);
			m_wanted = true;
		}
		m_wake.notify_one();
	}
	void Begin() {
		m_running.store(true, std::memory_order_relaxed);
		m_thread = std::jthread([this](const std::stop_token& stop) { Run(stop); });
	}
	void End() {
		m_running.store(false, std::memory_order_relaxed);
		if (m_thread.joinable()) {
			m_thread.request_stop();
			m_thread.join();
		}
	}

private:
	std::mutex                  m_mutex;
	std::condition_variable_any m_wake;
	bool                        m_wanted = false;
	std::atomic<bool>           m_asked {false}; // a line has been asked for since the last regular one
	std::atomic<bool>           m_running {false};
	std::jthread                m_thread; // last: it ends before the rest goes
};

Reporter g_reporter;

} // namespace

VkResult CreateBuffer(Group group, VmaAllocator allocator, const VkBufferCreateInfo* buffer_info,
                      const VmaAllocationCreateInfo* allocation_info, VkBuffer* buffer, VmaAllocation* allocation,
                      VmaAllocationInfo* result) {
	VmaAllocationCreateInfo tagged = *allocation_info;
	tagged.pUserData               = Tag(group);
	VmaAllocationInfo info {};
	const auto        created = vmaCreateBuffer(allocator, buffer_info, &tagged, buffer, allocation, &info);
	if (created == VK_SUCCESS) {
		g_counters.Add(group, OnCard(info.memoryType), static_cast<int64_t>(info.size));
	}
	if (result != nullptr) {
		*result = info;
	}
	return created;
}

void DestroyBuffer(VmaAllocator allocator, VkBuffer buffer, VmaAllocation allocation) {
	Gone(allocator, allocation);
	vmaDestroyBuffer(allocator, buffer, allocation);
}

VkResult CreateImage(Group group, VmaAllocator allocator, const VkImageCreateInfo* image_info,
                     const VmaAllocationCreateInfo* allocation_info, VkImage* image, VmaAllocation* allocation) {
	VmaAllocationCreateInfo tagged = *allocation_info;
	tagged.pUserData               = Tag(group);
	VmaAllocationInfo info {};
	const auto        created = vmaCreateImage(allocator, image_info, &tagged, image, allocation, &info);
	if (created == VK_SUCCESS) {
		g_counters.Add(group, OnCard(info.memoryType), static_cast<int64_t>(info.size));
	}
	return created;
}

void DestroyImage(VmaAllocator allocator, VkImage image, VmaAllocation allocation) {
	Gone(allocator, allocation);
	vmaDestroyImage(allocator, image, allocation);
}

void Move(Group group, VmaAllocator allocator, VmaAllocation allocation) {
	VmaAllocationInfo info {};
	vmaGetAllocationInfo(allocator, allocation, &info);
	const auto before = static_cast<Group>(reinterpret_cast<uintptr_t>(info.pUserData));
	if (before == group) {
		return;
	}
	vmaSetAllocationUserData(allocator, allocation, Tag(group));
	g_counters.Add(before, OnCard(info.memoryType), -static_cast<int64_t>(info.size));
	g_counters.Add(group, OnCard(info.memoryType), static_cast<int64_t>(info.size));
}

PFN_vkVoidFunction CountedFunction(const char* name, PFN_vkVoidFunction otherwise) {
	if (otherwise == nullptr || Interval() <= 0) {
		return otherwise;
	}
	if (std::strcmp(name, "vkAllocateMemory") == 0) {
		return reinterpret_cast<PFN_vkVoidFunction>(&AllocateOverlay);
	}
	if (std::strcmp(name, "vkFreeMemory") == 0) {
		return reinterpret_cast<PFN_vkVoidFunction>(&FreeOverlay);
	}
	return otherwise;
}

Snapshot Read() {
	Snapshot    snapshot;
	const auto* graphics = g_graphics.load(std::memory_order_acquire);
	if (graphics == nullptr) {
		return snapshot;
	}
	for (size_t i = 0; i < Groups; i++) {
		snapshot.groups[i] = g_counters.Of(static_cast<Group>(i), true);
	}
	// The pool counts its idle buffers itself, under its lock; they are in Scratch like the ones in use.
	auto&      scratch = snapshot.groups[static_cast<size_t>(Group::Scratch)];
	auto&      idle    = snapshot.groups[static_cast<size_t>(Group::Idle)];
	const auto waiting = std::min(static_cast<int64_t>(g_idle_scratch.load(std::memory_order_relaxed)), scratch);
	idle               = std::max<int64_t>(waiting, 0);
	scratch -= idle;
	snapshot.direct    = g_overlay.on_card.load(std::memory_order_relaxed);
	const auto totals  = ReadTotals(*graphics);
	snapshot.allocated = totals.allocated;
	snapshot.blocks    = totals.blocks;
	snapshot.pc        = totals.pc;
	snapshot.used      = totals.used;
	snapshot.budget    = totals.budget;
	snapshot.spilled   = g_counters.Of(Group::Buffers, false);
	snapshot.limit     = g_limit.load(std::memory_order_relaxed);
	snapshot.gives     = GiveBack::Enabled();
	snapshot.seconds   = (NowMs() - g_start_ms.load(std::memory_order_relaxed)) / 1000;
	return snapshot;
}

void Start(const GraphicContext& graphics) {
	const auto  heaps      = CardHeaps(graphics);
	const auto& properties = graphics.physical_device_memory_properties;
	uint32_t    types      = 0;
	for (uint32_t type = 0; type < properties.memoryTypeCount; type++) {
		types |= (heaps >> properties.memoryTypes[type].heapIndex & 1u) << type;
	}
	g_card_types.store(types, std::memory_order_relaxed);
	g_start_ms.store(NowMs(), std::memory_order_relaxed);
	g_graphics.store(&graphics, std::memory_order_release);
	if (Interval() > 0) {
		g_reporter.Begin();
	}
}

void Stop() {
	g_reporter.End();
	g_graphics.store(nullptr, std::memory_order_release);
}

void Failed() noexcept {
	if (g_graphics.load(std::memory_order_acquire) != nullptr && Interval() > 0 && g_failure_rule.Print(NowMs())) {
		Print(Why::Failed, Read());
	}
}

void SetLimit(uint64_t bytes) noexcept {
	const auto limit  = static_cast<int64_t>(std::min<uint64_t>(bytes, INT64_MAX));
	auto       lowest = g_limit.load(std::memory_order_relaxed);
	while ((lowest == 0 || limit < lowest) &&
	       !g_limit.compare_exchange_weak(lowest, limit, std::memory_order_relaxed)) {
	}
}

void NoteFreed(const Freed& idle, const Freed& kept) noexcept {
	if (idle.entries + kept.entries == 0) {
		return;
	}
	std::scoped_lock lock(g_freed.mutex);
	g_freed.idle.entries += idle.entries;
	g_freed.idle.bytes += idle.bytes;
	g_freed.kept.entries += kept.entries;
	g_freed.kept.bytes += kept.bytes;
}

void SetEmptyIdle(EmptyIdleFunction function) noexcept {
	g_empty_idle.store(function, std::memory_order_release);
}

VkResult EmptyAndTryAgain(VmaAllocator allocator, const std::function<VkResult()>& again) {
	const bool tell       = g_graphics.load(std::memory_order_acquire) != nullptr && Interval() > 0;
	auto       snapshot   = tell ? Read() : Snapshot {}; // from before: what filled the card
	const auto empty_idle = g_empty_idle.load(std::memory_order_acquire);
	const auto idle       = empty_idle != nullptr ? empty_idle() : Freed {};
	const auto kept       = EmptyKept(allocator);
	NoteFreed(idle, kept);
	const auto result = again();
	const bool rescued = result == VK_SUCCESS;
	if (tell && (!rescued || g_rescue_rule.Print(NowMs()))) {
		snapshot.emptied_idle = idle.entries;
		snapshot.emptied_kept = kept.entries;
		Print(rescued ? Why::Rescued : Why::FailedTwice, snapshot);
		if (!rescued) { // Always told, and the caller's own "failed" line, right after it, would say less.
			g_failure_rule.Told(NowMs());
		}
	}
	return result;
}

void NoteTight() noexcept {
	g_reporter.WantTight();
}

} // namespace Libs::Graphics::CardMemory
