// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/host_gpu/renderer/pipeline/descriptorHeap.h"

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/profiler.h"
#include "common/switches.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/masterSemaphore.h"

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <xxhash.h>

namespace Libs::Graphics {
namespace {

constexpr uint32_t   DescriptorHeapCount = 1024;
constexpr std::array DescriptorPoolSizes = {
    vk::DescriptorPoolSize {vk::DescriptorType::eStorageBuffer, 8192},
    vk::DescriptorPoolSize {vk::DescriptorType::eUniformBuffer, 4096},
    vk::DescriptorPoolSize {vk::DescriptorType::eSampledImage, 8192},
    vk::DescriptorPoolSize {vk::DescriptorType::eStorageImage, 1024},
    vk::DescriptorPoolSize {vk::DescriptorType::eSampler, 1024},
};

[[nodiscard]] inline uint64_t Mix64(uint64_t x) noexcept {
	x ^= x >> 30u;
	x *= 0xbf58476d1ce4e5b9ull;
	x ^= x >> 27u;
	x *= 0x94d049bb133111ebull;
	x ^= x >> 31u;
	return x;
}

[[nodiscard]] vk::DeviceSize InitialDescriptorBufferBytes() noexcept {
	// Default 8 MiB: modest footprint for 256 MiB BAR heaps (RTX 3090 without ReBAR),
	// holding ~3-4 frames of fight descriptors before wrapping or growing.
	uint64_t mb = 8;
	if (const char* text = KYTY_GETENV("KYTY_DESCRIPTOR_BUFFER_MB");
	    text != nullptr && text[0] != '\0') {
		const uint64_t parsed = std::strtoull(text, nullptr, 10);
		if (parsed >= 2 && parsed <= 256) {
			mb = parsed;
		}
	}
	return mb * 1024ull * 1024ull;
}

} // namespace

static bool DescPoolPreallocEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DESC_POOL_PREALLOC");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

bool DescriptorHeap::VerifyDescriptorBufferEnabled() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_VERIFY_DESCRIPTOR_BUFFER");
		return text != nullptr && text[0] != '\0' && std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

bool DescriptorHeap::DebugDescriptorBufferEnabled() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_DESCRIPTOR_BUFFER");
		return text != nullptr && text[0] != '\0' && std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

DescriptorHeap::DescriptorHeap(GraphicContext& graphics, MasterSemaphore& master_semaphore)
    : m_graphics(graphics), m_master_semaphore(master_semaphore) {
	if (m_graphics.descriptor_buffer_enabled) {
		InitDescriptorBuffer();
	} else {
		CreateDescriptorPool();
	}
}

DescriptorHeap::~DescriptorHeap() {
	if (m_db_buffer != nullptr) {
		MaybePrintDescriptorBufferStats(true);
		for (const auto& retired: m_db_retired) {
			if (retired.buffer != nullptr) {
				vmaDestroyBuffer(m_graphics.allocator, static_cast<VkBuffer>(retired.buffer),
				                 retired.allocation);
			}
		}
		m_db_retired.clear();
		vmaDestroyBuffer(m_graphics.allocator, static_cast<VkBuffer>(m_db_buffer), m_db_allocation);
		m_db_buffer     = nullptr;
		m_db_allocation = nullptr;
		m_db_mapped     = nullptr;
	}
	for (const auto pool: m_pools) {
		m_graphics.device.destroyDescriptorPool(pool, nullptr);
	}
}

void DescriptorHeap::InitDescriptorBuffer() {
	const auto& props    = m_graphics.descriptor_buffer_properties;
	m_db_alignment       = std::max<vk::DeviceSize>(1, props.descriptorBufferOffsetAlignment);
	m_sz_ubo             = std::max(props.uniformBufferDescriptorSize,
	                                props.robustUniformBufferDescriptorSize);
	m_sz_ssbo            = std::max(props.storageBufferDescriptorSize,
	                                props.robustStorageBufferDescriptorSize);
	m_sz_sampled_image   = props.sampledImageDescriptorSize;
	m_sz_storage_image   = props.storageImageDescriptorSize;
	m_sz_sampler         = props.samplerDescriptorSize;
	m_sz_combined_image  = props.combinedImageSamplerDescriptorSize;

	// Pre-populate null descriptors once via vkGetDescriptorEXT.
	const auto init_null = [&](vk::DescriptorType type, size_t sz,
	                           std::array<uint8_t, MaxDescriptorBytes>& out) {
		out.fill(0);
		if (sz == 0 || sz > MaxDescriptorBytes) {
			return;
		}
		vk::DescriptorGetInfoEXT info {};
		info.type = type;
		m_graphics.device.getDescriptorEXT(&info, sz, out.data());
	};
	init_null(vk::DescriptorType::eUniformBuffer, m_sz_ubo, m_null_ubo);
	init_null(vk::DescriptorType::eStorageBuffer, m_sz_ssbo, m_null_ssbo);
	init_null(vk::DescriptorType::eSampledImage, m_sz_sampled_image, m_null_sampled_image);
	init_null(vk::DescriptorType::eStorageImage, m_sz_storage_image, m_null_storage_image);
	// (Vulkan has no descriptor for "no sampler": asking for one is not allowed. m_null_sampler stays zero, and no draw uses it.)

	m_bda_cache.resize(BufferBdaCacheSize);
	m_buf_desc_cache.resize(BufferDescCacheSize);
	m_img_desc_cache.resize(ImageDescCacheSize);
	m_smp_desc_cache.resize(SamplerDescCacheSize);
	m_block_cache.resize(BlockReuseCacheSize);

	const vk::DeviceSize max_range = std::min(props.maxResourceDescriptorBufferRange,
	                                          props.maxSamplerDescriptorBufferRange);
	vk::DeviceSize       initial   = std::min(InitialDescriptorBufferBytes(), max_range);
	initial                        = (initial / m_db_alignment) * m_db_alignment;
	EXIT_IF(initial < 65536);
	CreateRingBuffer(initial, 0);
}

void DescriptorHeap::CreateRingBuffer(vk::DeviceSize capacity, uint64_t retire_tick) {
	if (m_db_buffer != nullptr) {
		m_db_retired.push_back({m_db_buffer, m_db_allocation, retire_tick});
		m_db_buffer     = nullptr;
		m_db_allocation = nullptr;
		m_db_mapped     = nullptr;
		m_db_address    = 0;
	}
	vk::BufferCreateInfo buf_info {};
	buf_info.size  = capacity;
	buf_info.usage = vk::BufferUsageFlagBits::eResourceDescriptorBufferEXT |
	                 vk::BufferUsageFlagBits::eSamplerDescriptorBufferEXT |
	                 vk::BufferUsageFlagBits::eShaderDeviceAddress;
	m_graphics.ShareBuffer(buf_info);
	const auto        vk_buf_info = static_cast<VkBufferCreateInfo>(buf_info);
	VkBuffer          raw_buf     = VK_NULL_HANDLE;
	VmaAllocationInfo alloc_out {};
	bool              in_bar      = false;
	// Prefer device-local + host-visible (BAR) for GPU read speed; fall back cleanly to
	// host-visible system memory if the 256 MiB BAR heap is missing or full (rebar=0).
	{
		VmaAllocationCreateInfo bar_alloc {};
		bar_alloc.usage          = VMA_MEMORY_USAGE_AUTO;
		bar_alloc.flags          = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
		                           VMA_ALLOCATION_CREATE_MAPPED_BIT;
		bar_alloc.requiredFlags  = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
		bar_alloc.preferredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
		if (vmaCreateBuffer(m_graphics.allocator, &vk_buf_info, &bar_alloc, &raw_buf,
		                    &m_db_allocation, &alloc_out) == VK_SUCCESS) {
			in_bar = true;
		}
	}
	if (raw_buf == VK_NULL_HANDLE) {
		VmaAllocationCreateInfo sys_alloc {};
		sys_alloc.usage          = VMA_MEMORY_USAGE_AUTO;
		sys_alloc.flags          = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
		                           VMA_ALLOCATION_CREATE_MAPPED_BIT;
		sys_alloc.requiredFlags  = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
		sys_alloc.preferredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
		const auto res = vmaCreateBuffer(m_graphics.allocator, &vk_buf_info, &sys_alloc, &raw_buf,
		                                 &m_db_allocation, &alloc_out);
		EXIT_IF(res != VK_SUCCESS);
	}
	m_db_buffer   = raw_buf;
	m_db_mapped   = static_cast<uint8_t*>(alloc_out.pMappedData);
	m_db_capacity = capacity;
	EXIT_IF(m_db_mapped == nullptr);
	VkMemoryPropertyFlags mem_props = 0;
	vmaGetAllocationMemoryProperties(m_graphics.allocator, m_db_allocation, &mem_props);
	m_db_coherent = (mem_props & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
	vk::BufferDeviceAddressInfo addr_info {};
	addr_info.buffer = m_db_buffer;
	m_db_address     = m_graphics.device.getBufferAddress(&addr_info);
	// Each fork lane has a heap of its own, and draws of two heaps can follow each other in one command buffer (a lane's tail,
	// then Thread_Gpu's own draws). That one's GraphicsState knows the bound ring by this number alone.
	static std::atomic<uint64_t> rings {0};
	m_db_generation  = rings.fetch_add(1, std::memory_order_relaxed) + 1u;
	m_db_total_alloc = 0;
	m_db_safe_tail   = 0;
	m_db_spans.clear();
	LOGF("DescriptorBuffer ring: %.2f MiB in %s (coherent=%s, align=%llu, gen=%" PRIu64 ")\n",
	     static_cast<double>(m_db_capacity) / (1024.0 * 1024.0),
	     in_bar ? "device-local BAR" : "host-visible system memory",
	     m_db_coherent ? "true" : "false", static_cast<unsigned long long>(m_db_alignment),
	     m_db_generation);
}

size_t DescriptorHeap::DescriptorSize(vk::DescriptorType type) const noexcept {
	switch (type) {
		case vk::DescriptorType::eUniformBuffer: return m_sz_ubo;
		case vk::DescriptorType::eStorageBuffer: return m_sz_ssbo;
		case vk::DescriptorType::eSampledImage: return m_sz_sampled_image;
		case vk::DescriptorType::eStorageImage: return m_sz_storage_image;
		case vk::DescriptorType::eSampler: return m_sz_sampler;
		case vk::DescriptorType::eCombinedImageSampler: return m_sz_combined_image;
		default: return 0;
	}
}

vk::DeviceAddress DescriptorHeap::ResolveBufferAddress(vk::Buffer buffer,
                                                       uint64_t   buffer_id_key) {
	if (buffer == nullptr) {
		return 0;
	}
	const uint64_t vk_handle = reinterpret_cast<uint64_t>(static_cast<VkBuffer>(buffer));
	if (buffer_id_key != 0) {
		const size_t slot  = static_cast<size_t>(Mix64(buffer_id_key)) & (BufferBdaCacheSize - 1u);
		auto&        entry = m_bda_cache[slot];
		if (entry.id_key == buffer_id_key && entry.vk_buf == vk_handle && entry.address != 0)
		    [[likely]] {
			m_db_stats.bda_hits++;
			return entry.address;
		}
		m_db_stats.bda_misses++;
		vk::BufferDeviceAddressInfo addr_info {};
		addr_info.buffer = buffer;
		const auto addr  = m_graphics.device.getBufferAddress(&addr_info);
		entry            = {buffer_id_key, vk_handle, addr};
		return addr;
	}
	m_db_stats.bda_misses++;
	vk::BufferDeviceAddressInfo addr_info {};
	addr_info.buffer = buffer;
	return m_graphics.device.getBufferAddress(&addr_info);
}

void DescriptorHeap::FillNullDescriptor(uint8_t* dst, vk::DescriptorType type) {
	switch (type) {
		case vk::DescriptorType::eUniformBuffer:
			std::memcpy(dst, m_null_ubo.data(), m_sz_ubo);
			return;
		case vk::DescriptorType::eStorageBuffer:
			std::memcpy(dst, m_null_ssbo.data(), m_sz_ssbo);
			return;
		case vk::DescriptorType::eSampledImage:
			std::memcpy(dst, m_null_sampled_image.data(), m_sz_sampled_image);
			return;
		case vk::DescriptorType::eStorageImage:
			std::memcpy(dst, m_null_storage_image.data(), m_sz_storage_image);
			return;
		case vk::DescriptorType::eSampler:
			std::memcpy(dst, m_null_sampler.data(), m_sz_sampler);
			return;
		default:
			EXIT("DescriptorHeap: unsupported null descriptor type %u\n",
			     static_cast<uint32_t>(type));
	}
}

void DescriptorHeap::FillBufferDescriptor(uint8_t* dst, vk::DescriptorType type, vk::Buffer buffer,
                                          vk::DeviceSize offset, vk::DeviceSize range,
                                          uint64_t buffer_id_key,
                                          vk::DeviceAddress known_base_bda) {
	if (buffer == nullptr || range == 0) {
		FillNullDescriptor(dst, type);
		return;
	}
	EXIT_IF(range == VK_WHOLE_SIZE);
	const vk::DeviceAddress base_bda =
	    known_base_bda != 0 ? known_base_bda : ResolveBufferAddress(buffer, buffer_id_key);
	EXIT_IF(base_bda == 0);
	const uint64_t address   = base_bda + offset;
	const uint32_t type_u32  = static_cast<uint32_t>(type);
	const size_t   desc_size = DescriptorSize(type);
	const size_t   slot =
	    static_cast<size_t>(Mix64(address ^ Mix64(range) ^ (uint64_t {type_u32} * 0x9e3779b97f4a7c15ull))) &
	    (BufferDescCacheSize - 1u);
	auto& entry = m_buf_desc_cache[slot];
	if (entry.size == desc_size && entry.address == address && entry.range == range &&
	    entry.type == type_u32) [[likely]] {
		m_db_stats.buf_hits++;
		std::memcpy(dst, entry.bytes.data(), desc_size);
		if (VerifyDescriptorBufferEnabled()) [[unlikely]] {
			std::array<uint8_t, MaxDescriptorBytes> fresh {};
			vk::DescriptorAddressInfoEXT            addr_info {};
			addr_info.address = address;
			addr_info.range   = range;
			vk::DescriptorGetInfoEXT                get_info {};
			get_info.type = type;
			if (type == vk::DescriptorType::eUniformBuffer) {
				get_info.data.pUniformBuffer = &addr_info;
			} else {
				get_info.data.pStorageBuffer = &addr_info;
			}
			m_graphics.device.getDescriptorEXT(&get_info, desc_size, fresh.data());
			if (std::memcmp(fresh.data(), entry.bytes.data(), desc_size) != 0) {
				NoteVerifyDiff("buffer-desc-cache");
			}
		}
		return;
	}
	m_db_stats.buf_misses++;
	m_db_stats.get_descriptor_calls++;
	vk::DescriptorAddressInfoEXT addr_info {};
	addr_info.address = address;
	addr_info.range   = range;
	vk::DescriptorGetInfoEXT     get_info {};
	get_info.type = type;
	if (type == vk::DescriptorType::eUniformBuffer) {
		get_info.data.pUniformBuffer = &addr_info;
	} else {
		get_info.data.pStorageBuffer = &addr_info;
	}
	m_graphics.device.getDescriptorEXT(&get_info, desc_size, entry.bytes.data());
	entry.address = address;
	entry.range   = range;
	entry.type    = type_u32;
	entry.size    = static_cast<uint8_t>(desc_size);
	std::memcpy(dst, entry.bytes.data(), desc_size);
}

void DescriptorHeap::FillImageDescriptor(uint8_t* dst, vk::DescriptorType type,
                                         uint64_t image_id_key, vk::ImageView view,
                                         vk::ImageLayout layout) {
	if (view == nullptr) {
		FillNullDescriptor(dst, type);
		return;
	}
	// Always include layout in the key: on AMD descriptorBufferImageLayoutIgnored == false,
	// so image descriptor bytes depend on the VkImageLayout.
	const uint64_t image_key = image_id_key;
	const uint64_t view_u64   = reinterpret_cast<uint64_t>(static_cast<VkImageView>(view));
	const uint32_t layout_u32 = static_cast<uint32_t>(layout);
	const uint32_t type_u32   = static_cast<uint32_t>(type);
	const size_t   desc_size  = DescriptorSize(type);
	const uint64_t key_mix =
	    Mix64(image_key) ^ Mix64(view_u64) ^
	    ((uint64_t {layout_u32} | (uint64_t {type_u32} << 16u)) * 0x9e3779b97f4a7c15ull);
	const size_t slot  = static_cast<size_t>(Mix64(key_mix)) & (ImageDescCacheSize - 1u);
	auto&        entry = m_img_desc_cache[slot];
	if (entry.size == desc_size && entry.image_key == image_key && entry.view == view_u64 &&
	    entry.layout == layout_u32 && entry.type == type_u32) [[likely]] {
		m_db_stats.img_hits++;
		std::memcpy(dst, entry.bytes.data(), desc_size);
		if (VerifyDescriptorBufferEnabled()) [[unlikely]] {
			std::array<uint8_t, MaxDescriptorBytes> fresh {};
			const vk::DescriptorImageInfo           img_info {nullptr, view, layout};
			vk::DescriptorGetInfoEXT                get_info {};
			get_info.type = type;
			if (type == vk::DescriptorType::eStorageImage) {
				get_info.data.pStorageImage = &img_info;
			} else {
				get_info.data.pSampledImage = &img_info;
			}
			m_graphics.device.getDescriptorEXT(&get_info, desc_size, fresh.data());
			if (std::memcmp(fresh.data(), entry.bytes.data(), desc_size) != 0) {
				NoteVerifyDiff("image-desc-cache");
			}
		}
		return;
	}
	m_db_stats.img_misses++;
	m_db_stats.get_descriptor_calls++;
	const vk::DescriptorImageInfo img_info {nullptr, view, layout};
	vk::DescriptorGetInfoEXT      get_info {};
	get_info.type = type;
	if (type == vk::DescriptorType::eStorageImage) {
		get_info.data.pStorageImage = &img_info;
	} else {
		get_info.data.pSampledImage = &img_info;
	}
	m_graphics.device.getDescriptorEXT(&get_info, desc_size, entry.bytes.data());
	entry.image_key = image_key;
	entry.view      = view_u64;
	entry.layout    = layout_u32;
	entry.type      = type_u32;
	entry.size      = static_cast<uint8_t>(desc_size);
	std::memcpy(dst, entry.bytes.data(), desc_size);
}

void DescriptorHeap::FillSamplerDescriptor(uint8_t* dst, vk::Sampler sampler) {
	if (sampler == nullptr) {
		FillNullDescriptor(dst, vk::DescriptorType::eSampler);
		return;
	}
	const uint64_t smp_u64   = reinterpret_cast<uint64_t>(static_cast<VkSampler>(sampler));
	const size_t   desc_size = m_sz_sampler;
	const size_t   slot      = static_cast<size_t>(Mix64(smp_u64)) & (SamplerDescCacheSize - 1u);
	auto&          entry     = m_smp_desc_cache[slot];
	if (entry.size == desc_size && entry.sampler == smp_u64) [[likely]] {
		m_db_stats.smp_hits++;
		std::memcpy(dst, entry.bytes.data(), desc_size);
		if (VerifyDescriptorBufferEnabled()) [[unlikely]] {
			std::array<uint8_t, MaxDescriptorBytes> fresh {};
			vk::DescriptorGetInfoEXT                get_info {};
			get_info.type          = vk::DescriptorType::eSampler;
			get_info.data.pSampler = &sampler;
			m_graphics.device.getDescriptorEXT(&get_info, desc_size, fresh.data());
			if (std::memcmp(fresh.data(), entry.bytes.data(), desc_size) != 0) {
				NoteVerifyDiff("sampler-desc-cache");
			}
		}
		return;
	}
	m_db_stats.smp_misses++;
	m_db_stats.get_descriptor_calls++;
	vk::DescriptorGetInfoEXT get_info {};
	get_info.type          = vk::DescriptorType::eSampler;
	get_info.data.pSampler = &sampler;
	m_graphics.device.getDescriptorEXT(&get_info, desc_size, entry.bytes.data());
	entry.sampler = smp_u64;
	entry.size    = static_cast<uint8_t>(desc_size);
	std::memcpy(dst, entry.bytes.data(), desc_size);
}

void DescriptorHeap::ReclaimDescriptorBuffer(uint64_t current_tick) {
	while (!m_db_retired.empty() && m_db_retired.front().tick < current_tick &&
	       m_master_semaphore.IsFree(m_db_retired.front().tick)) {
		const auto& r = m_db_retired.front();
		vmaDestroyBuffer(m_graphics.allocator, static_cast<VkBuffer>(r.buffer), r.allocation);
		m_db_retired.pop_front();
	}
	while (!m_db_spans.empty() && m_db_spans.front().tick < current_tick &&
	       m_master_semaphore.IsFree(m_db_spans.front().tick)) {
		m_db_spans.pop_front();
	}
	if (m_db_spans.empty()) {
		m_db_safe_tail = m_db_total_alloc;
	} else {
		uint64_t min_c = m_db_total_alloc;
		for (const auto& span: m_db_spans) {
			min_c = std::min(min_c, span.min_cursor);
		}
		m_db_safe_tail = min_c;
	}
}

void DescriptorHeap::PinCursorForTick(uint64_t consume_tick, uint64_t cursor,
                                      uint64_t end_cursor) {
	// A reused block can be older than what the last ReclaimDescriptorBuffer kept: from now on it is in use again, and the ring
	// must not write over it before this tick is done.
	m_db_safe_tail = std::min(m_db_safe_tail, cursor);
	if (!m_db_spans.empty() && m_db_spans.back().tick == consume_tick) {
		auto& back      = m_db_spans.back();
		back.min_cursor = std::min(back.min_cursor, cursor);
		back.end_cursor = std::max(back.end_cursor, end_cursor);
	} else {
		m_db_spans.push_back({consume_tick, cursor, end_cursor});
	}
}

std::pair<uint64_t, uint64_t> DescriptorHeap::HashDescriptorBlock(
    vk::DescriptorSetLayout layout, std::span<const uint8_t> bytes) noexcept {
	const uint64_t layout_u64 =
	    reinterpret_cast<uint64_t>(static_cast<VkDescriptorSetLayout>(layout));
	const XXH128_hash_t h128 = XXH3_128bits_withSeed(bytes.data(), bytes.size(), layout_u64);
	return {h128.low64, h128.high64};
}

vk::DeviceSize DescriptorHeap::CommitDescriptorBlock(
    vk::DescriptorSetLayout layout, std::span<const uint8_t> bytes, vk::DeviceSize aligned_size,
    uint64_t consume_tick, const std::pair<uint64_t, uint64_t>* precomputed_hash) {
	EXIT_IF(aligned_size == 0 || (aligned_size & (m_db_alignment - 1u)) != 0);
	m_db_stats.blocks_committed++;

	const uint64_t layout_u64 =
	    reinterpret_cast<uint64_t>(static_cast<VkDescriptorSetLayout>(layout));
	XXH128_hash_t h128 {};
	if (precomputed_hash != nullptr) {
		h128.low64  = precomputed_hash->first;
		h128.high64 = precomputed_hash->second;
	} else {
		h128 = XXH3_128bits_withSeed(bytes.data(), bytes.size(), layout_u64);
	}
	const size_t slot = static_cast<size_t>(h128.low64) & (BlockReuseCacheSize - 1u);
	auto&        cent = m_block_cache[slot];

	// Whole-block reuse: if an identical block is still alive in the ring within the safe
	// half-ring window, reuse its offset with zero WC writes and pin its cursor to consume_tick.
	if (cent.buffer_gen == m_db_generation && cent.layout_handle == layout_u64 &&
	    cent.hash_lo == h128.low64 && cent.hash_hi == h128.high64 &&
	    cent.raw_size == bytes.size() && cent.aligned_size == aligned_size &&
	    m_db_total_alloc >= cent.cursor &&
	    (m_db_total_alloc - cent.cursor) + aligned_size <= m_db_capacity / 2u) {
		if (VerifyDescriptorBufferEnabled()) [[unlikely]] {
			if (cent.verify_shadow.size() != bytes.size() ||
			    std::memcmp(cent.verify_shadow.data(), bytes.data(), bytes.size()) != 0) {
				NoteVerifyDiff("block-reuse-hash");
			}
		}
		PinCursorForTick(consume_tick, cent.cursor, cent.cursor + aligned_size);
		m_db_stats.blocks_reused++;
		return cent.offset;
	}

	// Ensure contiguous space in the ring (never straddle the physical end of the buffer).
	auto compute_start = [&]() -> uint64_t {
		const uint64_t phys_off = m_db_total_alloc % m_db_capacity;
		if (phys_off + aligned_size > m_db_capacity) {
			return m_db_total_alloc + (m_db_capacity - phys_off);
		}
		return m_db_total_alloc;
	};

	uint64_t start_cursor = compute_start();
	if ((start_cursor + aligned_size) - m_db_safe_tail > m_db_capacity) {
		ReclaimDescriptorBuffer(consume_tick);
		start_cursor = compute_start();
	}
	if ((start_cursor + aligned_size) - m_db_safe_tail > m_db_capacity) {
		// Ring is genuinely full with in-flight ticks: grow 2x and retire the old buffer.
		const auto& props = m_graphics.descriptor_buffer_properties;
		const vk::DeviceSize max_range = std::min(props.maxResourceDescriptorBufferRange,
		                                          props.maxSamplerDescriptorBufferRange);
		vk::DeviceSize next_cap = std::max(m_db_capacity * 2u, aligned_size * 4u);
		next_cap                = std::min(next_cap, max_range);
		next_cap                = (next_cap / m_db_alignment) * m_db_alignment;
		EXIT_IF(next_cap < aligned_size);
		m_db_stats.ring_grows++;
		CreateRingBuffer(next_cap, consume_tick);
		start_cursor = 0;
	}

	const vk::DeviceSize phys_offset = start_cursor % m_db_capacity;
	EXIT_IF((phys_offset & (m_db_alignment - 1u)) != 0 || phys_offset + aligned_size > m_db_capacity);
	std::memcpy(m_db_mapped + phys_offset, bytes.data(), bytes.size());
	if (!m_db_coherent) {
		vmaFlushAllocation(m_graphics.allocator, m_db_allocation, phys_offset, aligned_size);
	}

	m_db_total_alloc = start_cursor + aligned_size;
	m_db_stats.bytes_written += bytes.size();
	PinCursorForTick(consume_tick, start_cursor, m_db_total_alloc);

	cent.layout_handle = layout_u64;
	cent.hash_lo       = h128.low64;
	cent.hash_hi       = h128.high64;
	cent.buffer_gen    = m_db_generation;
	cent.cursor        = start_cursor;
	cent.offset        = phys_offset;
	cent.raw_size      = bytes.size();
	cent.aligned_size  = aligned_size;
	if (VerifyDescriptorBufferEnabled()) [[unlikely]] {
		cent.verify_shadow.assign(bytes.begin(), bytes.end());
	}
	return phys_offset;
}

void DescriptorHeap::NoteVerifyDiff(const char* kind) {
	m_db_stats.verify_diff++;
	if (m_db_stats.verify_diff <= 16) {
		std::printf("descriptor-buffer verify-diff #%" PRIu64 ": %s\n", m_db_stats.verify_diff,
		            kind);
		std::fflush(stdout);
	}
}

void DescriptorHeap::MaybePrintDescriptorBufferStats(bool force) {
	if (!DebugDescriptorBufferEnabled() && !VerifyDescriptorBufferEnabled()) {
		return;
	}
	const auto now = std::chrono::steady_clock::now();
	if (!force && now - m_db_stats.last_print < std::chrono::seconds(5)) {
		return;
	}
	const auto pct = [](uint64_t hits, uint64_t total) -> double {
		return total != 0 ? 100.0 * static_cast<double>(hits) / static_cast<double>(total) : 0.0;
	};
	const uint64_t buf_tot = m_db_stats.buf_hits + m_db_stats.buf_misses;
	const uint64_t img_tot = m_db_stats.img_hits + m_db_stats.img_misses;
	const uint64_t smp_tot = m_db_stats.smp_hits + m_db_stats.smp_misses;
	const uint64_t bnd_tot = m_db_stats.offset_binds_emitted + m_db_stats.offset_binds_skipped;
	std::printf(
	    "descriptor-buffer: blocks=%" PRIu64 " reuse=%.1f%% written=%.2fMiB | "
	    "cache(buf=%.1f%% img=%.1f%% smp=%.1f%%) getDesc=%" PRIu64 " | "
	    "offsets(emit=%" PRIu64 " skip=%.1f%%) grows=%" PRIu64 " verify-diff=%" PRIu64 "\n",
	    m_db_stats.blocks_committed, pct(m_db_stats.blocks_reused, m_db_stats.blocks_committed),
	    static_cast<double>(m_db_stats.bytes_written) / (1024.0 * 1024.0),
	    pct(m_db_stats.buf_hits, buf_tot), pct(m_db_stats.img_hits, img_tot),
	    pct(m_db_stats.smp_hits, smp_tot), m_db_stats.get_descriptor_calls,
	    m_db_stats.offset_binds_emitted, pct(m_db_stats.offset_binds_skipped, bnd_tot),
	    m_db_stats.ring_grows, m_db_stats.verify_diff);
	std::fflush(stdout);
	const uint64_t keep_diff = m_db_stats.verify_diff;
	m_db_stats               = {};
	m_db_stats.verify_diff   = keep_diff;
	m_db_stats.last_print    = now;
}

vk::DescriptorSet DescriptorHeap::Commit(vk::DescriptorSetLayout layout) {
	KYTY_PROFILER_FUNCTION();
	EXIT_IF(layout == nullptr);
	if (m_pools.empty()) {
		CreateDescriptorPool();
	}

	auto&             sets = m_sets[layout];
	const auto        tick = m_master_semaphore.CurrentTick();
	vk::DescriptorSet set;
	if (!sets.fresh.empty()) {
		set = sets.fresh.back();
		sets.fresh.pop_back();
	} else if (!sets.used.empty() && sets.used.front().tick < tick &&
	           m_master_semaphore.IsFree(sets.used.front().tick)) {
		set = sets.used.front().set;
		sets.used.pop_front();
	} else {
		Allocate(layout, sets.fresh);
		set = sets.fresh.back();
		sets.fresh.pop_back();
	}
	sets.used.push_back({set, tick});
	return set;
}

void DescriptorHeap::Allocate(vk::DescriptorSetLayout layout, std::vector<vk::DescriptorSet>& sets) {
	std::array<vk::DescriptorSetLayout, DescriptorSetBatch> layouts;
	layouts.fill(layout);
	std::array<vk::DescriptorSet, DescriptorSetBatch> batch {};

	vk::DescriptorSetAllocateInfo allocate {};
	allocate.pSetLayouts = layouts.data();
	for (uint32_t attempt = 0; attempt < 2; attempt++) {
		allocate.descriptorPool = m_pools.back();
		for (uint32_t count = DescriptorSetBatch; count != 0; count /= 2) {
			allocate.descriptorSetCount = count;
			const auto result = m_graphics.device.allocateDescriptorSets(&allocate, batch.data());
			if (result == vk::Result::eSuccess) {
				sets.insert(sets.end(), batch.begin(), batch.begin() + count);
				return;
			}
			EXIT_IF(result != vk::Result::eErrorOutOfPoolMemory &&
			        result != vk::Result::eErrorFragmentedPool);
		}
		CreateDescriptorPool();
	}
	EXIT("DescriptorHeap: a new descriptor pool cannot hold one set\n");
}

void DescriptorHeap::CreateDescriptorPool() {
	const uint32_t scale = DescPoolPreallocEnabled() ? 4u : 1u;
	std::array<vk::DescriptorPoolSize, DescriptorPoolSizes.size()> scaled = DescriptorPoolSizes;
	for (auto& s: scaled) {
		s.descriptorCount *= scale;
	}
	vk::DescriptorPoolCreateInfo create {};
	create.maxSets       = DescriptorHeapCount * scale;
	create.poolSizeCount = static_cast<uint32_t>(scaled.size());
	create.pPoolSizes    = scaled.data();
	vk::DescriptorPool pool;
	EXIT_IF(m_graphics.device.createDescriptorPool(&create, nullptr, &pool) != vk::Result::eSuccess);
	m_pools.push_back(pool);
}

} // namespace Libs::Graphics
