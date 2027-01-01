// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_CARDMEMORY_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_CARDMEMORY_H_

#include "graphics/host_gpu/cardMemoryLine.h"
#include "graphics/host_gpu/giveBack.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <atomic>
#include <functional>
#include <vk_mem_alloc.h>

namespace Libs::Graphics {
struct GraphicContext;
}

// The log's "card-memory: " line: how the graphics card's memory splits between the game and what the engine adds
// (cardMemoryLine.h has the groups). A thread of its own writes it every 30 seconds, one goes out when a cache cleanup gets
// over its last limit, and one when there was no memory for a request.
//
// KYTY_CARD_MEMORY=0: no lines, no thread, and the overlay's library gets the driver's own functions. What stays also then,
// because it would take a second way through every allocation: the groups are still counted (about 10 to 30 ns for each buffer
// or picture that is made, kept, reused or freed). Another number: the seconds between lines, 2 to 3600 (1: 30).
//
// What the engine takes from the allocator goes through the four functions below, in place of vmaCreateBuffer,
// vmaDestroyBuffer, vmaCreateImage and vmaDestroyImage. The allocation carries its group (its user data). A few places that
// UFC 6 does not use (descriptor buffers, bindless tables, the splash picture, debug buffers) still call the allocator
// themselves: what they take shows up as "other".
namespace Libs::Graphics::CardMemory {

VkResult CreateBuffer(Group group, VmaAllocator allocator, const VkBufferCreateInfo* buffer_info,
                      const VmaAllocationCreateInfo* allocation_info, VkBuffer* buffer, VmaAllocation* allocation,
                      VmaAllocationInfo* result = nullptr);
void     DestroyBuffer(VmaAllocator allocator, VkBuffer buffer, VmaAllocation allocation);
VkResult CreateImage(Group group, VmaAllocator allocator, const VkImageCreateInfo* image_info,
                     const VmaAllocationCreateInfo* allocation_info, VkImage* image, VmaAllocation* allocation);
void     DestroyImage(VmaAllocator allocator, VkImage image, VmaAllocation allocation);
// The allocation belongs to `group` from now on. The caller owns the allocation or holds the lock that guards it.
void Move(Group group, VmaAllocator allocator, VmaAllocation allocation);

// The overlay's drawing library takes its memory straight from the driver: what it gets in place of vkAllocateMemory and
// vkFreeMemory, which counts for Group::Overlay. Any other name: `otherwise`.
[[nodiscard]] PFN_vkVoidFunction CountedFunction(const char* name, PFN_vkVoidFunction otherwise);

// The working buffers that wait in the tiler's pool, in bytes. Called under the pool's own lock: one store.
inline std::atomic<uint64_t> g_idle_scratch {0};
inline void                  NoteIdleScratch(uint64_t bytes) noexcept {
	g_idle_scratch.store(bytes, std::memory_order_relaxed);
}

// KYTY_CARD_GIVE_BACK (giveBack.h). Frees deleted pictures that are kept for reuse, the ones that wait longest first. Only what the
// list holds. Any thread (vma.cpp; the tiler's part: TileManager::GiveBackIdle).
[[nodiscard]] Freed GiveBackKept(VmaAllocator allocator, const GiveBack::Order& order, uint64_t frame);
// All of them, whatever their age.
[[nodiscard]] Freed EmptyKept(VmaAllocator allocator);
// The same for the idle working buffers: the tiler tells how, when there is a pool.
using EmptyIdleFunction = Freed (*)();
void SetEmptyIdle(EmptyIdleFunction function) noexcept;
// For the next line.
void NoteFreed(const Freed& idle, const Freed& kept) noexcept;

// There was no memory for a picture or a working buffer: empties both lists, asks `again` once more and writes a "rescued" or a
// "failed" line. On the thread that asked, whatever locks it holds: the lists' own locks are taken after any other and with
// nothing taken behind them.
[[nodiscard]] VkResult EmptyAndTryAgain(VmaAllocator allocator, const std::function<VkResult()>& again);
// Only for a request whose failure ends the game or that is not repeated. The game goes on without frame generation's pictures, and
// two of them (FrameGen::Capture, Swapchain::EnsureFgUiImage) are asked for again in every frame: that would empty the lists in every frame.
template <typename Make>
[[nodiscard]] VkResult TryTwice(Group group, VmaAllocator allocator, const Make& make) {
	const VkResult result = make();
	if (GiveBack::Enabled() && result == VK_ERROR_OUT_OF_DEVICE_MEMORY && group != Group::FrameGen) [[unlikely]] {
		return EmptyAndTryAgain(allocator, make);
	}
	return result;
}

// While the allocator exists.
void Start(const GraphicContext& graphics);
void Stop();

// There was no memory: writes the line, on this thread, before whoever asked ends the game.
void Failed() noexcept;

// From how many bytes in use on a cache throws out whatever it can. Each cache tells its own once; the lowest counts.
void SetLimit(uint64_t bytes) noexcept;
// The cache cleanups tell in each pass whether they are over it. When one gets there, the line comes at once, but no two of
// them within the time between two lines; the 30-second thread writes it. While the card stays over the limit, the
// 30-second line says "tight" in place of "now".
void NoteTight() noexcept;
inline void NoteCollector(bool critical, bool& before) noexcept {
	if (critical != before) [[unlikely]] {
		before = critical;
		if (critical) {
			NoteTight();
		}
	}
}

// All counters now. Asks the driver once (about a millisecond on some): not for the graphics thread.
[[nodiscard]] Snapshot Read();

// The allocator's own totals and the driver's (vma.cpp).
struct Totals {
	int64_t allocated = 0; // handed out by the allocator, in the card's memory ...
	int64_t blocks    = 0; // ... and what it holds there
	int64_t pc        = 0; // handed out in the PC's memory
	int64_t used      = -1;
	int64_t budget    = 0;
};
[[nodiscard]] Totals ReadTotals(const GraphicContext& graphics) noexcept;
// The heaps that count as the card's: with a card of its own those on the card, else all, as in
// GraphicContext::GetDeviceMemoryUsage. One bit per heap.
[[nodiscard]] uint32_t CardHeaps(const GraphicContext& graphics) noexcept;

} // namespace Libs::Graphics::CardMemory

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_CARDMEMORY_H_
