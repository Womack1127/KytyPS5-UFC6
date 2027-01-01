// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Guest memory that the card writes, for fork_tables_tests (included by forkHooks/engine.h in place of its own). What
// the card writes stays on the card, and its pages are held (reading them at their address faults), until a download has
// put the bytes into the backing. The engine's own functions decide which bytes these are, note the card's writes, put a
// download's bytes into the backing and compare what was used too early (fork_tables_cut.inc); the page tracker, the
// recording of a download and the fault are a model of MemoryTracker, QueueReadback and ReadMemory.
#ifndef TESTS_FORKTABLES_CARDMEMORY_H_
#define TESTS_FORKTABLES_CARDMEMORY_H_

#include "graphics/host_gpu/rangeSet.h"
#if __has_include("graphics/host_gpu/renderer/oldTables.h")
#include "graphics/host_gpu/renderer/oldTables.h"
#define FORK_TABLES_COUNTED // (An engine without it still builds the tests, which then show what is wrong there.)
#endif

#include <deque>
#include <shared_mutex>

namespace Libs::LibKernel::Memory {

enum class Kind : uint8_t { Backed, Unbacked, BeingMapped }; // BeingMapped: neither can be read just now.

struct GuestMemory {
	static constexpr uint64_t PageSize  = 4096;
	static constexpr uint32_t PageWords = PageSize / 4u;
	static constexpr uint32_t Pages     = 64;
	alignas(PageSize) std::array<uint32_t, size_t {Pages} * PageWords> words {};
	std::array<Kind, Pages>              kind {};
	std::array<std::atomic<bool>, Pages> held {};     // The page hint.
	std::array<std::atomic<bool>, Pages> game_wrote {}; // The game wrote there, and the card has not seen it yet.
	std::array<uint64_t, Pages>          token {};    // The download that lets the page go; 0: none. Under `tracker`.
	std::mutex                           tracker;
	std::shared_mutex                    lock;        // As GuestBackingStore::m_mutex.
	std::atomic<uint64_t>                writes {0};  // BackingWriteGeneration.
	std::atomic<uint32_t>                faults {0};  // Reads of a worker at the address of a held page.
	std::function<void(uint64_t)>        read_done;   // Behind a worker's read of the backing,
	bool (*look_ahead)() = [] { return false; };      // or one of a thread that prepares draws ahead.

	void Reset() {
		words.fill(0);
		kind.fill(Kind::Backed);
		token.fill(0);
		for (uint32_t page = 0; page < Pages; page++) {
			held[page]       = false;
			game_wrote[page] = false;
		}
		faults = 0;
	}
	[[nodiscard]] uint64_t Address(uint32_t word) const { return reinterpret_cast<uint64_t>(words.data() + word); }
	[[nodiscard]] uint32_t Page(uint64_t address) const {
		const auto page = (address - Address(0)) / PageSize;
		EXIT_IF(address < Address(0) || page >= Pages);
		return static_cast<uint32_t>(page);
	}
	template <class F>
	[[nodiscard]] bool AllPages(uint64_t address, uint64_t size, F&& f) const {
		for (uint32_t page = Page(address); page <= Page(address + size - 1u); page++) {
			if (!f(page)) {
				return false;
			}
		}
		return true;
	}
};
inline GuestMemory g_memory;

inline uint64_t BackingWriteGeneration() { return g_memory.writes.load(std::memory_order_acquire); }
inline bool     TryReadBacking(uint64_t address, void* data, uint64_t size) {
	auto& m = g_memory;
	{
		const std::shared_lock lock(m.lock);
		if (!m.AllPages(address, size, [&](uint32_t page) { return m.kind[page] == Kind::Backed; })) {
			return false;
		}
		std::memcpy(data, reinterpret_cast<const void*>(address), size);
	}
	if (m.read_done && (Graphics::t_fork != nullptr || m.look_ahead())) {
		m.read_done(address);
	}
	return true;
}
inline bool TryReadUnbacked(uint64_t address, void* data, uint64_t size) {
	auto& m = g_memory;
	if (!m.AllPages(address, size, [&](uint32_t page) { return m.kind[page] == Kind::Unbacked; })) {
		return false;
	}
	if (!m.AllPages(address, size, [&](uint32_t page) { return !m.held[page]; })) {
		m.faults++;
	}
	std::memcpy(data, reinterpret_cast<const void*>(address), size);
	return true;
}
inline void WriteBacking(uint64_t address, const void* data, uint64_t size) {
	{
		const std::lock_guard lock(g_memory.lock);
		std::memcpy(reinterpret_cast<void*>(address), data, size);
	}
	g_memory.writes.fetch_add(1, std::memory_order_acq_rel);
}

} // namespace Libs::LibKernel::Memory

namespace vk {
struct BufferCopy {
	uint64_t srcOffset = 0, dstOffset = 0, size = 0;
};
using Buffer = const void*;
} // namespace vk

namespace Libs::Graphics {

inline constexpr uint64_t TRACKER_PAGE_SIZE = LibKernel::Memory::GuestMemory::PageSize;
inline bool               AbSelected(const char*) noexcept;
inline bool               AbFeatureOff() noexcept { return false; }
constexpr bool            GpuReadQueueEnabled() { return true; } // (As the launcher sets it.)
inline struct {
	uint32_t address_writes = 0;
} g_gpu_read_queue;

// A buffer in the card's memory that this side can read, and the queue that copies into it.
class Buffer {
public:
	explicit Buffer(uint64_t size): m_bytes(size) {}
	[[nodiscard]] vk::Buffer          Handle() const { return m_bytes.data(); }
	[[nodiscard]] std::span<uint8_t> Mapped() { return m_bytes; }
	void                              Invalidate(uint64_t, uint64_t) {}

private:
	std::vector<uint8_t> m_bytes;
};
struct ReadbackQueue {
	uint64_t Copy(vk::Buffer, vk::Buffer, const std::vector<vk::BufferCopy>&, int, uint64_t) { return 1; }
	void     Wait(uint64_t) {}
};

class BufferCache {
public:
	BufferCache(): m_readback_queue(std::make_unique<ReadbackQueue>()) {
		// (The engine has one cache. Its threads remember clean tables by this number, and what they have asked by the frame.)
		static uint32_t caches = 0;
		m_gpu_dirty_generation = uint64_t {++caches} << 32u;
#ifdef FORK_TABLES_COUNTED
		m_old_tables.StartAt(caches << 12u);
#endif
	}
	// What the fork asks of the engine's class.
	[[nodiscard]] uint64_t BufferSetGeneration() const { return 0; }
	[[nodiscard]] uint64_t GpuDirtyGeneration() const { return m_gpu_dirty_generation; }
	void                   ApplyForkTouches(const std::vector<const void*>&) {}
	[[nodiscard]] bool     IsPageGpuDirtyHint(uint64_t address) const {
		return LibKernel::Memory::g_memory.held[LibKernel::Memory::g_memory.Page(address)].load(std::memory_order_relaxed);
	}
	// As the engine's: a held page, bytes on the card, or some on their way.
	[[nodiscard]] bool UnmapNeedsDrain(uint64_t vaddr, uint64_t size) {
		return !LibKernel::Memory::g_memory.AllPages(vaddr, size, [](uint32_t page) { return !LibKernel::Memory::g_memory.held[page]; }) ||
		       m_gpu_modified_ranges.Intersects(vaddr, size) || InFlightIntersects(vaddr, size);
	}
	[[nodiscard]] bool HasGpuDirtyBytes(uint64_t vaddr, uint64_t size);
	[[nodiscard]] bool InFlightIntersects(uint64_t vaddr, uint64_t size);
	void               PruneInFlight();
	void               TickFrame();
	void               NoteAddressWrites(uint64_t shader_hash);
	uint64_t           InflightWriteTick(uint64_t begin, uint64_t end, uint64_t completed);
	void               EndTick() { m_scheduler.tick++; } // The open command buffer is submitted, and done.

	// GPU thread: a compute step writes these words. It has a binding from `before` words in front of them to `after` behind
	// them, and all of that counts as written: the engine does not know which bytes of it a shader stores to. They stay on
	// the card.
	void CardWrites(uint64_t address, std::span<const uint32_t> values, uint32_t before = 0, uint32_t after = 0);
	// GPU thread: a shader stores a word by its address. Nothing is held for it; the write log has an entry for "anywhere".
	void CardStores(uint64_t address, uint32_t value);
	// GPU thread: a download of the whole pages is recorded: on its own queue, or with the commands (told by its tick).
	void StartDownload(uint64_t address, uint64_t size, bool own_queue);
	// Any thread: the oldest download that is not yet in the backing arrives. False: there is none.
	bool Arrives();
	// GPU thread, as ReadGuestOnGpuThread: held pages are read from the backing if these bytes are not the card's, else
	// the read faults, downloads and waits.
	void ReadOnGpuThread(uint64_t address, uint32_t* data, uint64_t size);
	// The game writes a word (at a held page it faults and waits first), and the command processor writes a label where the
	// card has written (OverwriteGpuBytes).
	void GameWrites(uint64_t address, uint32_t value);
	void LabelWrite(uint64_t address, uint32_t value);
	// GPU thread, behind a stream: downloads everything that is on the card.
	void DownloadAll();
	[[nodiscard]] uint64_t Counted(uint32_t kind, uint32_t result) const {
#ifdef FORK_TABLES_COUNTED
		return m_old_tables.Counted(static_cast<OldTables::Kind>(kind), static_cast<OldTables::Result>(result));
#else
		return kind + result != 0 ? 0u : 0u;
#endif
	}

	struct QueuedReadback;
#define FORK_TABLES_MEMBERS
#include "fork_tables_cut.inc"
#undef FORK_TABLES_MEMBERS

private:
	friend struct CounterChecks;
	struct Download {
		uint64_t                                                token = 0;
		std::vector<std::pair<uint64_t, std::vector<uint32_t>>> bytes;
		std::vector<std::pair<uint64_t, uint64_t>>              pages;
		std::shared_ptr<QueuedReadback>                         queued;
	};
	struct Scheduler { // CommandScheduler's part.
		struct Semaphore {
			static int Handle() { return 0; }
		};
		std::array<std::atomic<bool>, 4096> published {};
		uint64_t                            tick = 1;
		[[nodiscard]] bool                  IsPublished(uint64_t download) const { return published[download]; }
		[[nodiscard]] uint64_t              CurrentTick() const { return tick; }
		static Semaphore                    GetMasterSemaphore() { return {}; }
	};
	struct Tracker { // MemoryTracker's.
		static void               FinalizeReadback(uint64_t address, uint64_t size, uint64_t token);
		[[nodiscard]] static bool IsRegionCpuCleanHint(uint64_t address, uint64_t size) {
			return LibKernel::Memory::g_memory.AllPages(address, size, [](uint32_t page) { return !LibKernel::Memory::g_memory.game_wrote[page]; });
		}
	};
	void NoteGpuWrite(uint64_t vaddr, uint64_t size);
	void PublishQueuedReadback(QueuedReadback& request);
	void ProbePageTable() {}
	static bool ReadbackAgeEnabled() { return false; }

	RangeSet                     m_gpu_modified_ranges;
	std::map<uint64_t, uint32_t> m_card; // Address -> word: the card's own copy, of what it wrote or was bound.
	Scheduler                    m_scheduler;
	Tracker                      m_memory_tracker;
	uint64_t                     m_readback_token = 0, m_gc_tick = 0;
	std::mutex                   m_downloads_lock;
	std::deque<Download>         m_downloads;
};

} // namespace Libs::Graphics

#endif // TESTS_FORKTABLES_CARDMEMORY_H_
