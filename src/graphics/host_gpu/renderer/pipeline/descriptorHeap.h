// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DESCRIPTORHEAP_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DESCRIPTORHEAP_H_

#include "common/common.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <span>
#include <unordered_map>
#include <vector>
#include <vk_mem_alloc.h>

namespace Libs::Graphics {

struct GraphicContext;
class MasterSemaphore;

class DescriptorHeap {
public:
	DescriptorHeap(GraphicContext& graphics, MasterSemaphore& master_semaphore);
	~DescriptorHeap();
	KYTY_CLASS_NO_COPY(DescriptorHeap);

	[[nodiscard]] vk::DescriptorSet Commit(vk::DescriptorSetLayout layout);

	// --- KYTY_DESCRIPTOR_BUFFER=1 API (active only when graphics.descriptor_buffer_enabled) ---
	[[nodiscard]] bool              DescriptorBufferActive() const noexcept { return m_db_buffer != nullptr; }
	[[nodiscard]] vk::DeviceAddress DescriptorBufferAddress() const noexcept { return m_db_address; }
	[[nodiscard]] uint64_t          DescriptorBufferGeneration() const noexcept { return m_db_generation; }
	[[nodiscard]] vk::DeviceSize    DescriptorBufferAlignment() const noexcept { return m_db_alignment; }
	[[nodiscard]] size_t            DescriptorSize(vk::DescriptorType type) const noexcept;

	// Resolve a VkBuffer's device address, optionally cached by packed BufferId generation
	// key ((gen << 32) | index) so a destroyed & recreated VkBuffer never hits a stale address.
	[[nodiscard]] vk::DeviceAddress ResolveBufferAddress(vk::Buffer buffer, uint64_t buffer_id_key = 0);

	// Write one descriptor's raw bytes into `dst` (using per-resource byte caches; falls back
	// to vkGetDescriptorEXT on cache miss). All sizes/alignments come from device properties.
	void FillBufferDescriptor(uint8_t* dst, vk::DescriptorType type, vk::Buffer buffer,
	                          vk::DeviceSize offset, vk::DeviceSize range,
	                          uint64_t buffer_id_key = 0, vk::DeviceAddress known_base_bda = 0);
	void FillImageDescriptor(uint8_t* dst, vk::DescriptorType type, uint64_t image_id_key,
	                         vk::ImageView view, vk::ImageLayout layout);
	void FillSamplerDescriptor(uint8_t* dst, vk::Sampler sampler);
	void FillNullDescriptor(uint8_t* dst, vk::DescriptorType type);

	// Commit an assembled descriptor set block (`bytes`, length `raw_size`, aligned up to
	// `aligned_size`) into the ring buffer, fenced by `consume_tick` (the consuming command
	// buffer's tick). Reuses an identical still-alive block from this tick or a recent tick
	// with zero WC writes whenever possible.
	[[nodiscard]] static std::pair<uint64_t, uint64_t> HashDescriptorBlock(
	    vk::DescriptorSetLayout layout, std::span<const uint8_t> bytes) noexcept;
	[[nodiscard]] vk::DeviceSize CommitDescriptorBlock(
	    vk::DescriptorSetLayout layout, std::span<const uint8_t> bytes,
	    vk::DeviceSize aligned_size, uint64_t consume_tick,
	    const std::pair<uint64_t, uint64_t>* precomputed_hash = nullptr);

	void NoteOffsetBindSkipped() noexcept { m_db_stats.offset_binds_skipped++; }
	void NoteOffsetBindEmitted() noexcept { m_db_stats.offset_binds_emitted++; }
	// --- KYTY_VERIFY_DESCRIPTOR_BUFFER=1 (RenderExecutor::VerifyDescriptorBufferSets) ---
	enum VerifyDiff : uint32_t {
		DiffBuffer,  // a buffer: which one, from where, how much
		DiffPicture, // a picture's view or its layout
		DiffSampler,
		DiffPlace,   // the card was not told (again) where the sets are, or a binding lies outside of its set
		DiffCache,   // the heap remembers another descriptor than the driver makes, or another set under the same hash
		VerifyDiffCount
	};
	void NoteVerifyDiff(VerifyDiff diff, const char* what, uint64_t a = 0, uint64_t b = 0);
	void NoteVerified() noexcept { m_db_stats.verified++; }
	// The driver's own answer, past the caches here. No buffer or view: the null descriptor.
	void NewDescriptor(uint8_t* dst, vk::DescriptorType type, const vk::DescriptorBufferInfo* buffer,
	                   const vk::DescriptorImageInfo* image);
	// What the ring has at `offset` (a set this heap placed).
	void ReadRing(vk::DeviceSize offset, std::span<uint8_t> bytes) const;
	// Behind a draw or step whose offsets were `sent` or not: whether the ring is the bound one, and whether nothing has pushed
	// or bound a classic set since they were sent. Seen in Vulkan's own calls, not by what the engine says of itself.
	void CheckSetsInPlace(vk::CommandBuffer command, bool graphics, bool sent);
	static void NoteRingBound(vk::CommandBuffer command, vk::DeviceAddress address) noexcept;
	// From now on classic sets are seen. Behind InstallCommandHooks; without the switch it does nothing.
	static void WatchClassicSets();
	void MaybePrintDescriptorBufferStats(bool force = false);

	[[nodiscard]] static bool VerifyDescriptorBufferEnabled() noexcept;
	[[nodiscard]] static bool DebugDescriptorBufferEnabled() noexcept;

private:
	static constexpr uint32_t DescriptorSetBatch     = 32;
	static constexpr size_t   MaxDescriptorBytes     = 64;
	static constexpr size_t   BufferBdaCacheSize     = 16384; // power of 2
	static constexpr size_t   BufferDescCacheSize    = 16384; // power of 2
	static constexpr size_t   ImageDescCacheSize     = 16384; // power of 2
	static constexpr size_t   SamplerDescCacheSize   = 4096;  // power of 2
	static constexpr size_t   BlockReuseCacheSize    = 8192;  // power of 2

	// Sets are never returned to the driver: a set is handed out again once the GPU has finished
	// the tick it was last used in. In steady state no set is allocated at all (allocation was
	// about 4% of the GPU thread in ASTRO BOT's Sky Garden).
	struct Used {
		vk::DescriptorSet set;
		uint64_t          tick = 0;
	};
	struct Sets {
		std::vector<vk::DescriptorSet> fresh;
		std::deque<Used>               used; // In tick order.
	};

	struct BufferBdaEntry {
		uint64_t          id_key  = 0;
		uint64_t          vk_buf  = 0;
		vk::DeviceAddress address = 0;
	};
	struct BufferDescEntry {
		uint64_t                               address = 0;
		uint64_t                               range   = 0;
		uint32_t                               type    = 0;
		uint8_t                                size    = 0;
		std::array<uint8_t, MaxDescriptorBytes> bytes {};
	};
	struct ImageDescEntry {
		uint64_t                               image_key = 0;
		uint64_t                               view      = 0;
		uint32_t                               layout    = 0;
		uint32_t                               type      = 0;
		uint8_t                                size      = 0;
		std::array<uint8_t, MaxDescriptorBytes> bytes {};
	};
	struct SamplerDescEntry {
		uint64_t                               sampler = 0;
		uint8_t                                size    = 0;
		std::array<uint8_t, MaxDescriptorBytes> bytes {};
	};
	struct BlockCacheEntry {
		uint64_t         layout_handle = 0;
		uint64_t         hash_lo       = 0;
		uint64_t         hash_hi       = 0;
		uint64_t         buffer_gen    = 0;
		uint64_t         cursor        = 0;
		vk::DeviceSize   offset        = 0;
		vk::DeviceSize   raw_size      = 0;
		vk::DeviceSize   aligned_size  = 0;
		// Populated only when KYTY_VERIFY_DESCRIPTOR_BUFFER=1 to verify zero hash collisions.
		std::vector<uint8_t> verify_shadow;
	};
	struct TickSpan {
		uint64_t tick       = 0;
		uint64_t min_cursor = 0;
		uint64_t end_cursor = 0;
	};
	struct RetiredBuffer {
		vk::Buffer    buffer     = nullptr;
		VmaAllocation allocation = nullptr;
		uint64_t      tick       = 0;
	};
	struct DbStats {
		uint64_t blocks_committed     = 0;
		uint64_t blocks_reused        = 0;
		uint64_t bytes_written        = 0;
		uint64_t buf_hits             = 0;
		uint64_t buf_misses           = 0;
		uint64_t img_hits             = 0;
		uint64_t img_misses           = 0;
		uint64_t smp_hits             = 0;
		uint64_t smp_misses           = 0;
		uint64_t bda_hits             = 0;
		uint64_t bda_misses           = 0;
		uint64_t get_descriptor_calls = 0;
		uint64_t ring_grows           = 0;
		uint64_t offset_binds_emitted = 0;
		uint64_t offset_binds_skipped = 0;
		uint64_t verified             = 0; // Since the start, as the next one.
		std::array<uint64_t, VerifyDiffCount> diffs {};
		std::chrono::steady_clock::time_point last_print = std::chrono::steady_clock::now();
	};

	void Allocate(vk::DescriptorSetLayout layout, std::vector<vk::DescriptorSet>& sets);
	void CreateDescriptorPool();
	void InitDescriptorBuffer();
	void CreateRingBuffer(vk::DeviceSize capacity, uint64_t retire_tick);
	void ReclaimDescriptorBuffer(uint64_t current_tick);
	void PinCursorForTick(uint64_t consume_tick, uint64_t cursor, uint64_t end_cursor);

	GraphicContext&                                   m_graphics;
	MasterSemaphore&                                  m_master_semaphore;
	std::vector<vk::DescriptorPool>                   m_pools;
	std::unordered_map<vk::DescriptorSetLayout, Sets> m_sets;

	friend struct DrawTemplateTestAccess;

	// Descriptor buffer ring state (allocated only when descriptor_buffer_enabled).
	vk::Buffer                 m_db_buffer         = nullptr;
	VmaAllocation              m_db_allocation     = nullptr;
	uint8_t*                   m_db_mapped         = nullptr;
	vk::DeviceAddress          m_db_address        = 0;
	vk::DeviceSize             m_db_capacity       = 0;
	vk::DeviceSize             m_db_alignment      = 1;
	bool                       m_db_coherent       = true;
	uint64_t                   m_db_generation     = 0; // No other ring of any heap has the same (CreateRingBuffer).
	uint64_t                   m_db_total_alloc    = 0;
	uint64_t                   m_db_safe_tail      = 0;
	std::deque<TickSpan>       m_db_spans;
	std::deque<RetiredBuffer>  m_db_retired;

	// Cached descriptor sizes and null descriptors from device properties.
	size_t m_sz_ubo              = 0;
	size_t m_sz_ssbo             = 0;
	size_t m_sz_sampled_image    = 0;
	size_t m_sz_storage_image    = 0;
	size_t m_sz_sampler          = 0;
	size_t m_sz_combined_image   = 0;
	std::array<uint8_t, MaxDescriptorBytes> m_null_ubo {};
	std::array<uint8_t, MaxDescriptorBytes> m_null_ssbo {};
	std::array<uint8_t, MaxDescriptorBytes> m_null_sampled_image {};
	std::array<uint8_t, MaxDescriptorBytes> m_null_storage_image {};
	std::array<uint8_t, MaxDescriptorBytes> m_null_sampler {};

	// Direct-mapped per-resource byte caches and whole-block reuse cache.
	std::vector<BufferBdaEntry>   m_bda_cache;
	std::vector<BufferDescEntry>  m_buf_desc_cache;
	std::vector<ImageDescEntry>   m_img_desc_cache;
	std::vector<SamplerDescEntry> m_smp_desc_cache;
	std::vector<BlockCacheEntry>  m_block_cache;
	DbStats                       m_db_stats;
	struct DbSaid { // What of the counts since the start is in AllHeaps.
		bool                                  counted  = false;
		uint64_t                              verified = 0;
		std::array<uint64_t, VerifyDiffCount> diffs {};
	};
	DbSaid m_db_said;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DESCRIPTORHEAP_H_
