// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "common/assert.h"
#include "common/common.h"
#include "common/debugCounters.h"
#include "common/emulatorConfig.h"
#include "common/file.h"
#include "common/logging/log.h"
#include "common/profiler.h"
#include "common/stringUtils.h"
#include "common/threads.h"
#include "common/switches.h"
#include "common/uniqueFunction.h"
#include "graphics/guest_gpu/gpu_defs.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/host_gpu/portability.h"
#include "graphics/guest_gpu/hardwareContext.h"
#include "graphics/guest_gpu/pm4.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/chainOrder.h"
#include "graphics/host_gpu/renderer/passCensus.h"
#include "graphics/host_gpu/renderer/cache/faultManager.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/dispatchThreadGroups.h"
#include "graphics/host_gpu/renderer/frameCensus.h"
#include "graphics/host_gpu/renderer/gpuZones.h"
#include "graphics/host_gpu/renderer/image/image.h"
#include "graphics/host_gpu/renderer/image/imageInfo.h"
#include "graphics/host_gpu/renderer/pipeline/descriptors.h"
#include "graphics/host_gpu/renderer/pipeline/pipelineCache.h"
#include "graphics/host_gpu/renderer/pipeline/shaderResourceBarrier.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"
#include "graphics/shader/recompiler/ir/passes/BindingLayout.h"
#include "graphics/shader/shader.h"
#include "kernel/eventQueue.h"
#include "kernel/memory.h"
#include "kernel/pthread.h"
#include "libs/errno.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <map>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <xxhash.h>

namespace Libs::Graphics {
void DebugRegisterDumpAddress(uint64_t address);

// A BVH traversal reads its nodes, instance records and bottom-level BVHs by address. A page
// missing from the BDA page table reads zero until the fault is processed, a frame later; Astro
// Bot relights each probe once, so the rays of those first dispatches all missed and the probes
// stayed black. The SDK's BVHs start with "PSR_BVHL" and give their size at +16: this finds the
// ones a compute shader's SRT points to and has the buffer cache hold them (and the BVHs their
// instance records name) before the dispatch.
static void PrefetchBvhs(BufferCache& buffers,
                         const ShaderRecompiler::IR::ResourceSnapshot& resources) {
	constexpr uint32_t MagicLow    = 0x5f525350u; // "PSR_"
	constexpr uint32_t MagicHigh   = 0x4c485642u; // "BVHL"
	constexpr uint64_t MaxBvhBytes = 1ull << 30u;
	if (resources.user_data.size() < 2u) {
		return;
	}
	const auto read = [](uint64_t address, uint32_t* words, uint32_t count) {
		return address >= 0x100000u && (address & 3u) == 0u &&
		       LibKernel::Memory::TryReadBacking(address, words, count * sizeof(uint32_t));
	};
	// Returns the BVH's size when `header` starts one and all of it is mapped.
	const auto bvh_size = [&](uint64_t header, std::array<uint32_t, 24>& head) -> uint64_t {
		if (!read(header, head.data(), 24) || head[0] != MagicLow || head[1] != MagicHigh) {
			return 0;
		}
		const uint64_t size = head[4] | (uint64_t {head[5]} << 32u);
		uint32_t       last = 0;
		if (size < 256u || size > MaxBvhBytes || !read((header + size - 4u) & ~uint64_t {3}, &last, 1)) {
			return 0;
		}
		return size;
	};
	const uint64_t srt = resources.user_data[0] | (uint64_t {resources.user_data[1]} << 32u);
	std::array<uint32_t, 24> table {};
	if (!read(srt, table.data(), 24)) {
		return;
	}
	static std::unordered_map<uint64_t, uint64_t> held; // Bottom-level header -> size.
	for (uint32_t word = 0; word + 1u < table.size(); word += 2u) {
		const uint64_t header = table[word] | (uint64_t {table[word + 1u]} << 32u);
		std::array<uint32_t, 24> head {};
		const auto size = bvh_size(header, head);
		if (size == 0) {
			continue;
		}
		(void)buffers.FindBuffer(header, size);
		// Instance records (128 bytes, the bottom-level pointer / 8 in dwords 12 and 13) follow
		// the nodes.
		const uint64_t nodes     = (uint64_t {head[22]} + 1u) << 6u;
		const uint64_t instances = head[12] | (uint64_t {head[13]} << 32u);
		if (instances < 0x100u || instances >= size || nodes > size) {
			continue;
		}
		const auto count = std::min<uint64_t>((size - instances) >> 7u, 1u << 16u);
		for (uint64_t index = 0; index < count; index++) {
			std::array<uint32_t, 2> pointer {};
			if (!read(header + instances + (index << 7u) + 48u, pointer.data(), 2)) {
				break;
			}
			const uint64_t bottom =
			    (pointer[0] | (uint64_t {pointer[1] & 0x003fffffu} << 32u)) << 3u;
			if (bottom == 0 || held.contains(bottom)) {
				continue;
			}
			std::array<uint32_t, 24> bottom_head {};
			const auto bottom_size = bvh_size(bottom, bottom_head);
			held.emplace(bottom, bottom_size);
			if (bottom_size != 0) {
				(void)buffers.FindBuffer(bottom, bottom_size);
			}
		}
	}
}

// KYTY_SORT_PREFETCH=1: the PS5 Pro BVH build's large sort (blocks of 512 entries: counting step
// 6994d87e15c11062, sort de7aec62a55e1183; blocks of 2048: fdecf3b35cc79655, 0c85ac374f9111e6)
// writes its second list and its look-back status (256 DWORDs per block) by address. A store to a page missing from the BDA page table is dropped and the group leaves at its
// next loop: UFC 6's four largest menu objects came out of the sort scrambled. A static object is
// built once, so a fault pass a frame later is too late: hold the pages before the dispatch.
static void PrefetchSort(RenderContext& context, uint64_t shader_hash,
                         const ShaderRecompiler::IR::ResourceSnapshot& resources) {
	const bool count_step = shader_hash == 0x6994d87e15c11062ull || shader_hash == 0xfdecf3b35cc79655ull;
	const bool sort_step  = shader_hash == 0xde7aec62a55e1183ull || shader_hash == 0x0c85ac374f9111e6ull;
	constexpr uint64_t EntrySize   = 16;
	constexpr uint64_t RowSize     = 256 * sizeof(uint32_t);
	constexpr uint64_t MaxEntries  = 1u << 22u;
	if (!count_step && !sort_step) [[likely]] {
		return;
	}
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_SORT_PREFETCH");
		return text != nullptr && text[0] == '1';
	}();
	const auto& user = resources.user_data;
	if (!enabled || user.size() < 11u) {
		return;
	}
	const auto address = [](uint32_t low, uint32_t high) {
		return low | (uint64_t {high & 0xffffu} << 32u);
	};
	std::array<uint32_t, 2> status_words {};
	if (!LibKernel::Memory::TryReadBacking(address(user[0], user[1]) + 0x20u, status_words.data(),
	                                       sizeof(status_words))) {
		return;
	}
	const uint64_t status = address(status_words[0], status_words[1]);
	const uint64_t group  = user[10] & 0xffffu;
	// The entry count is in GPU memory. The two lists lie back to back, so the sort gets their
	// capacity from the distance.
	// ponytail: the counting step only knows one list and takes 256 blocks (the menu's largest object
	// needs 42 of 2048 entries); pass the count along if a game sorts more.
	uint64_t entries = 256u * group;
	uint64_t wanted  = 0;
	uint64_t held    = 0;
	// The sizes are upper bounds and can cover pages the guest never committed: hold every run of
	// readable pages (asking for one unbroken mapping left the largest object out).
	const auto hold = [&](uint64_t start, uint64_t size) {
		constexpr uint64_t PageSize = BufferCache::CACHING_PAGESIZE;
		const uint64_t     end      = start + size;
		uint64_t           run      = start;
		wanted += size;
		const auto flush = [&](uint64_t run_end) {
			if (run_end > run) {
				(void)context.GetBufferCache().FindBuffer(run, run_end - run);
				held += run_end - run;
			}
		};
		for (uint64_t page = start; page < end;) {
			const uint64_t next = std::min(end, (page & ~(PageSize - 1u)) + PageSize);
			uint32_t       word = 0;
			if (!LibKernel::Memory::TryReadBacking(page & ~uint64_t {3}, &word, sizeof(word))) {
				flush(page);
				run = next;
			}
			page = next;
		}
		flush(end);
	};
	uint64_t list = 0;
	if (sort_step) {
		const uint64_t first  = address(user[2], user[3]);
		const uint64_t second = address(user[4], user[5]);
		list                  = std::min(first, second);
		const uint64_t bytes  = std::max(first, second) - list;
		if (bytes != 0 && bytes <= MaxEntries * EntrySize) {
			entries = bytes / EntrySize;
			hold(list, bytes * 2u);
		}
	}
	const uint64_t rows = group != 0 ? (entries + group - 1u) / group : 0;
	if (rows != 0) {
		hold(status, rows * RowSize);
	}
	static uint32_t printed = 0;
	if (sort_step && entries > 1000u && printed < 200u) {
		printed++;
		std::printf("sort-prefetch: cs %016" PRIx64 " lists 0x%" PRIx64 " entries %" PRIu64
		            " status 0x%" PRIx64 " rows %" PRIu64 " held 0x%" PRIx64 " of 0x%" PRIx64 "%s\n",
		            shader_hash, list, entries, status, rows, held, wanted,
		            context.IsMapped(status, std::max<uint64_t>(rows * RowSize, 1u)) &&
		                    (list == 0 || context.IsMapped(list, entries * EntrySize * 2u))
		                ? ""
		                : " (not one mapping)");
		std::fflush(stdout);
	}
}

// Asked per dispatch: reading the environment each time cost about 1% of the GPU thread.
static bool BvhCheckEnabled() {
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_BVH_CHECK") != nullptr;
	return enabled;
}

// KYTY_DEBUG_BVH_CHECK=<hash>: walks, on the CPU, the BVH that compute shader traverses (its
// header pointer is at SRT+40) and reports its shape: a cycle or garbage there makes the
// shader's traversal loop endless.
static void DebugCheckBvh(const ShaderRecompiler::IR::CompiledShaderInfo& program,
                          const ShaderRecompiler::IR::ResourceSnapshot& resources,
                          const uint32_t* groups) {
	static const uint64_t hash = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_BVH_CHECK");
		return text != nullptr ? std::strtoull(text, nullptr, 16) : 0ull;
	}();
	if (hash == 0 || program.shader_hash != hash) {
		return;
	}
	static std::atomic<uint32_t> calls {0};
	const auto call = calls.fetch_add(1, std::memory_order_relaxed);
	if (call >= 6u && call % 200u != 0u) {
		return;
	}
	const auto read = [](uint64_t address, uint32_t* words, uint32_t count) {
		return LibKernel::Memory::TryReadBacking(address, words, count * sizeof(uint32_t));
	};
	std::printf("bvh-check: call=%u groups=%ux%ux%u user_data_base=%u user_data=%zu\n", call,
	            groups[0], groups[1], groups[2], program.user_data_base,
	            resources.user_data.size());
	for (size_t i = 0; i < resources.images.size(); i++) {
		const auto&    image   = resources.images[i];
		const uint64_t address = ((uint64_t {image.dwords[1] & 0xffu} << 32u) | image.dwords[0]) << 8u;
		DebugRegisterDumpAddress(address);
		if (call < 2u) {
			std::printf("bvh-check: image %zu address=0x%" PRIx64 " : %08x %08x %08x %08x %08x %08x %08x %08x\n",
			            i, address, image.dwords[0], image.dwords[1], image.dwords[2],
			            image.dwords[3], image.dwords[4], image.dwords[5], image.dwords[6],
			            image.dwords[7]);
		}
	}
	if (resources.user_data.size() < 2u) {
		std::fflush(stdout);
		return;
	}
	const uint64_t srt = resources.user_data[0] | (uint64_t {resources.user_data[1]} << 32u);
	std::array<uint32_t, 24> table {};
	if (!read(srt, table.data(), 24)) {
		std::printf("bvh-check: srt=0x%016" PRIx64 " unreadable\n", srt);
		std::fflush(stdout);
		return;
	}
	std::printf("bvh-check: srt=0x%016" PRIx64 " :", srt);
	for (const auto word: table) {
		std::printf(" %08x", word);
	}
	const uint64_t header = table[10] | (uint64_t {table[11]} << 32u);
	std::array<uint32_t, 32> head {};
	if (!read(header, head.data(), 32)) {
		std::printf("\nbvh-check: header=0x%016" PRIx64 " unreadable\n", header);
		std::fflush(stdout);
		return;
	}
	std::printf("\nbvh-check: header=0x%016" PRIx64 " :", header);
	for (const auto word: head) {
		std::printf(" %08x", word);
	}
	const uint64_t base      = header & ~uint64_t {0xff};
	const uint64_t instances = header + (head[12] | (uint64_t {head[13]} << 32u));
	const uint64_t last      = head[22] | (uint64_t {head[23] & 0x3ffu} << 32u);
	std::printf("\nbvh-check: instances=0x%016" PRIx64 " last_index=%" PRIu64 "\n", instances, last);
	std::fflush(stdout);

	std::vector<uint32_t>        stack {37u};
	std::unordered_map<uint32_t, uint32_t> seen;
	uint32_t boxes = 0, leaves = 0, revisits = 0, out_of_range = 0, unreadable = 0, zero = 0;
	uint32_t printed = 0, steps = 0, odd_kind = 0, dead_instances = 0;
	while (!stack.empty() && steps < 40000u) {
		const auto id = stack.back();
		stack.pop_back();
		steps++;
		if (seen[id]++ != 0u) {
			revisits++;
			continue;
		}
		const auto kind  = id & 7u;
		const auto index = id >> 3u;
		if (kind == 4u || kind == 5u) {
			std::array<uint32_t, 16> node {};
			if (index + (kind == 5u ? 1u : 0u) > last) {
				out_of_range++;
				continue;
			}
			if (!read(base + (uint64_t {index} << 6u), node.data(), 16)) {
				unreadable++;
				continue;
			}
			boxes++;
			if (std::ranges::all_of(node, [](uint32_t word) { return word == 0u; })) {
				zero++;
			}
			if (printed < 6u) {
				printed++;
				std::printf("bvh-check: box id=0x%x children=%08x %08x %08x %08x w4=%08x w5=%08x\n",
				            id, node[0], node[1], node[2], node[3], node[4], node[5]);
				std::array<float, 32> wide {};
				if (read(base + (uint64_t {index} << 6u), reinterpret_cast<uint32_t*>(wide.data()),
				         32)) {
					std::printf("bvh-check: box floats:");
					for (uint32_t w = 4; w < 32; w++) {
						std::printf(" %g", static_cast<double>(wide[w]));
					}
					std::printf("\n");
				}
			}
			for (uint32_t child = 0; child < 4u; child++) {
				if (node[child] != ~0u) {
					stack.push_back(node[child]);
				}
			}
		} else if (kind == 6u) {
			odd_kind++;
		} else {
			std::array<uint32_t, 16> record {};
			const auto address = kind == 7u ? header + 0x80u : instances + (uint64_t {index} << 7u);
			if (!read(address, record.data(), 16)) {
				unreadable++;
				continue;
			}
			leaves++;
			if (record[15] <= 0x00ffffffu) {
				dead_instances++;
			}
			if (leaves <= 4u) {
				std::printf("bvh-check: leaf id=0x%x record=0x%016" PRIx64 " :", id, address);
				for (const auto word: record) {
					std::printf(" %08x", word);
				}
				std::printf("\n");
			}
		}
	}
	std::printf("bvh-check: steps=%u boxes=%u leaves=%u dead_instances=%u revisits=%u "
	            "out_of_range=%u unreadable=%u zero_boxes=%u kind6=%u left=%zu\n",
	            steps, boxes, leaves, dead_instances, revisits, out_of_range, unreadable, zero,
	            odd_kind, stack.size());
	std::fflush(stdout);
}

static bool FillSourcesDisjoint(std::span<const ShaderRecompiler::IR::DescriptorValue> sources,
                                 GuestRange destination, uint32_t output_buffer = UINT32_MAX) {
	for (uint32_t i = 0; i < sources.size(); ++i) {
		if (i == output_buffer) continue;
		const auto source = DecodeNativeDescriptor<ShaderBufferResource>(sources[i]);
		const auto bytes  = source.GetSize();
		if (source.Base48() < destination.End() && destination.address < source.Base48() + bytes)
			return false;
	}
	return true;
}

void RenderExecutor::SyncHtileReads(const ShaderComputeInputInfo& input) {
	auto& cache = m_context.GetTextureCache();
	if (!cache.HasStaleHtile()) {
		return;
	}
	const auto& program   = *input.stage.program;
	const auto& resources = *input.stage.resources;
	const auto  count     = std::min(program.info.buffers.size(), resources.buffers.size());
	// KYTY_NO_HTILE_SYNTH=1 (diagnostic, the title black tiles at resolution steps): reads never synthesize
	// HTile from depth. KYTY_DEBUG_HTILE_SYNTH=1 names the first 300 reads that may synthesize.
	static const bool no_synth  = KYTY_GETENV("KYTY_NO_HTILE_SYNTH") != nullptr;
	static const bool log_synth = KYTY_GETENV("KYTY_DEBUG_HTILE_SYNTH") != nullptr;
	for (size_t i = 0; i < count && !no_synth; i++) {
		if (!program.info.buffers[i].read) {
			continue;
		}
		const auto descriptor = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]);
		const auto size       = descriptor.GetSize();
		if (descriptor.Base48() != 0 && size != 0) {
			if (log_synth) [[unlikely]] {
				static std::atomic<uint32_t> logs {0};
				if (logs.fetch_add(1, std::memory_order_relaxed) < 300) {
					std::printf("htile-synth-read: cs %016" PRIx64 " buffer %zu base=0x%" PRIx64 " size=0x%" PRIx64
					            " written=%d\n",
					            program.shader_hash, i, descriptor.Base48(), static_cast<uint64_t>(size),
					            program.info.buffers[i].written ? 1 : 0);
					std::fflush(stdout);
				}
			}
			cache.SyncHtile(descriptor.Base48(), size);
		}
	}
	// Then the written ranges: what the dispatch writes over a stale surface's HTile is the guest's
	// own data from now on (a read later must not synthesize HTile over it).
	// Only ranges of a real buffer: a write through a window over a large part of memory (BDA-style
	// descriptors) says nothing about which bytes changed, and Yotei's cascade binning needs the
	// synthesis.
	constexpr uint64_t MaxWrittenRange = 16ull << 20u;
	for (size_t i = 0; i < count && cache.HasStaleHtile(); i++) {
		if (!program.info.buffers[i].written) {
			continue;
		}
		const auto descriptor = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]);
		const auto size       = descriptor.GetSize();
		if (descriptor.Base48() != 0 && size != 0 && size <= MaxWrittenRange) {
			cache.DropStaleHtile(descriptor.Base48(), size, "a compute dispatch");
		}
	}
}

void RenderExecutor::RecordHtileRewriteClear(const ShaderComputeInputInfo& input) {
	const auto& program   = *input.stage.program;
	const auto& resources = *input.stage.resources;
	if (program.info.has_bitwise_xor) {
		return;
	}
	auto&      cache = m_context.GetTextureCache();
	const auto count = std::min(program.info.buffers.size(), resources.buffers.size());
	uint64_t   meta  = 0;
	for (size_t i = 0; i < count; i++) {
		if (!program.info.buffers[i].written) {
			continue;
		}
		const auto descriptor = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]);
		if (!cache.IsMeta(descriptor.Base48())) {
			continue;
		}
		if (meta != 0 || !program.info.buffers[i].read) {
			return; // Several metadata surfaces, or a write-only clear handled by consumption.
		}
		meta = descriptor.Base48();
	}
	if (meta != 0) {
		(void)cache.ClearMeta(meta);
	}
}

bool RenderExecutor::TryConsumeComputeMetaClear(const ShaderComputeInputInfo& input,
                                                const CommandBuffer& buffer, uint32_t group_x,
                                                uint32_t group_y, uint32_t group_z, uint32_t mode,
                                                bool consume) {
	const auto& program   = *input.stage.program;
	const auto& resources = *input.stage.resources;
	if (resources.buffers.size() != program.info.buffers.size()) {
		EXIT("compute runtime buffer count does not match shader metadata\n");
	}
	auto& cache = buffer.GetContext().GetTextureCache();
	// KYTY_NO_COMPUTE_META_CLEAR=1 (diagnostic, the title black tiles): a dispatch writing a metadata
	// address always runs instead of being replaced by a metadata clear.
	static const bool no_meta_clear = KYTY_GETENV("KYTY_NO_COMPUTE_META_CLEAR") != nullptr;
	if (no_meta_clear) {
		return false;
	}
	for (uint32_t i = 0; i < program.info.buffers.size(); i++) {
		const auto& resource   = program.info.buffers[i];
		const auto  descriptor = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]);
		// A metadata resource that is also read is not proven to be a full overwrite. Execute it
		// conservatively instead of replacing the dispatch with a coarse full-surface clear.
		if ((!resource.written || resource.read) && cache.IsMeta(descriptor.Base48())) {
			return false;
		}
	}
	// Only an HTile writer becomes a metadata clear: a dispatch writing exactly one buffer and no image,
	// that buffer exactly a known HTile range (the title clears cs 89bdd959103d4835, HTile init cs 6557023d /
	// 291b5b44). A dispatch writing other bytes over a metadata address reuses that memory for its own
	// data (transient pools): replacing it drops those writes. The title cs 98b52e5c writes five pool buffers
	// and in replays one of them lands on a depth target's HTile; replaced, it wrote no fighter box count
	// and cs b092a36d looped on the garbage there until the GPU hung; single-buffer pool
	// shaders (b80af84a, d793e734, cda58bd5, cloth 99c47b82 ...) lost their output the same way.
	// KYTY_META_CLEAR_LOOSE=1 replaces every dispatch that writes a metadata address, as before.
	static const bool loose = KYTY_GETENV("KYTY_META_CLEAR_LOOSE") != nullptr;
	uint32_t written_buffers = 0;
	for (uint32_t i = 0; i < program.info.buffers.size(); i++) {
		if (program.info.buffers[i].written &&
		    DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]).Base48() != 0) {
			written_buffers++;
		}
	}
	const bool writes_image =
	    std::ranges::any_of(program.info.images, [](const auto& image) { return image.written; });

	if (!program.info.has_bitwise_xor) {
		for (uint32_t i = 0; i < program.info.buffers.size(); i++) {
			const auto& resource = program.info.buffers[i];
			if (resource.written) {
				const auto descriptor =
				    DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]);
				// KYTY_DEBUG_HTILE_FORCE_PENDING=1 (test of KYTY_HTILE_LATE_CLEAR): HTile fills
				// are not consumed here, so each goes through the pending note and late take.
				static const bool force_pending =
				    KYTY_GETENV("KYTY_DEBUG_HTILE_FORCE_PENDING") != nullptr;
				if (force_pending && cache.IsHtileMeta(descriptor.Base48())) {
					return false;
				}
				if (!cache.IsMeta(descriptor.Base48())) {
					continue;
				}
				// A proven uniform fill of exactly this buffer: its HTile word says whether the
				// stencil is cleared too (SMEM, bits 9:8, is 0). The title cs 89bdd959103d4835 fills 0.
				ShaderBufferResource fill_descriptor {};
				uint32_t             fill_value = 0;
				uint64_t             fill_size  = 0;
				const bool           fill =
				    ResolveComputeBufferFill(input, group_x, group_y, group_z, mode, fill_descriptor,
				                             fill_value, fill_size) &&
				    fill_descriptor.Base48() == descriptor.Base48();
				const bool stencil_cleared = fill && ((fill_value >> 8u) & 3u) == 0;
				const bool single = written_buffers == 1 && !writes_image;
				if (!loose && !(single && cache.IsExactHtileRange(descriptor.Base48(), descriptor.GetSize()))) {
					// A proven fill with the "cleared" HTile word (ZMASK 0) over an HTile base whose
					// registered range has another size (a depth target of another size is bound there
					// next, the title cs 89bdd959 once per run) clears it and writes its bytes as well, which
					// the PS5 does too; a pool zero fill over a retired HTile (cs 7e80065d) the same.
					const bool clears = single && fill && (fill_value & 0xfu) == 0;
					if (clears) {
						(void)cache.ClearMeta(descriptor.Base48(), stencil_cleared);
					}
					static const bool log_refused = KYTY_GETENV("KYTY_DEBUG_META_CONSUME") != nullptr;
					if (log_refused) [[unlikely]] {
						static std::mutex                             refused_mutex;
						static std::unordered_map<uint64_t, uint32_t> refused_counts;
						std::scoped_lock                              refused_lock(refused_mutex);
						const uint32_t n = ++refused_counts[program.shader_hash];
						if (n <= 4 || (n & (n - 1)) == 0) {
							std::printf("meta-clear-refused: cs %016" PRIx64 " #%u buffer %u base=0x%" PRIx64
							            " size=0x%" PRIx64 " written=%u image=%d fill=%d value=%08x: runs%s\n",
							            program.shader_hash, n, i, descriptor.Base48(),
							            static_cast<uint64_t>(descriptor.GetSize()), written_buffers,
							            writes_image ? 1 : 0, fill ? 1 : 0, fill_value,
							            clears ? ", clear recorded" : "");
							std::fflush(stdout);
						}
					}
					return false;
				}
				if (cache.ClearMeta(descriptor.Base48(), stencil_cleared)) {
					// KYTY_DEBUG_META_CONSUME=1: every shader whose dispatch became a metadata clear, the
					// first 16 per shader and then each power-of-two count (the game may reuse a retired
					// HTile's memory as an ordinary buffer: the replaced dispatch then never writes it).
					static const bool log_consume = KYTY_GETENV("KYTY_DEBUG_META_CONSUME") != nullptr;
					if (log_consume) [[unlikely]] {
						static std::mutex                             consume_mutex;
						static std::unordered_map<uint64_t, uint32_t> consume_counts;
						std::scoped_lock                              consume_lock(consume_mutex);
						const uint32_t n = ++consume_counts[program.shader_hash];
						if (n <= 16 || (n & (n - 1)) == 0) {
							std::printf("meta-consume: cs %016" PRIx64 " #%u buffer %u base=0x%" PRIx64
							            " size=0x%" PRIx64 " groups=%ux%ux%u fill=%d value=%08x consume=%d\n",
							            program.shader_hash, n, i, descriptor.Base48(),
							            static_cast<uint64_t>(descriptor.GetSize()), group_x, group_y, group_z,
							            fill ? 1 : 0, fill_value, consume ? 1 : 0);
							std::fflush(stdout);
						}
					}
					static const bool log_clear = KYTY_GETENV("KYTY_DEBUG_HTILE_SYNTH") != nullptr;
					if (log_clear) [[unlikely]] {
						static std::atomic<uint32_t> logs {0};
						if (logs.fetch_add(1, std::memory_order_relaxed) < 300) {
							std::printf("compute-meta-clear: cs %016" PRIx64 " buffer %u base=0x%" PRIx64
							            " size=0x%" PRIx64 " consume=%d fill=%d value=%08x stencil=%d\n",
							            program.shader_hash, i, descriptor.Base48(),
							            static_cast<uint64_t>(descriptor.GetSize()), consume ? 1 : 0,
							            fill ? 1 : 0, fill_value, stencil_cleared ? 1 : 0);
							std::fflush(stdout);
						}
					}
					return consume;
				}
			}
		}
	}
	return false;
}

bool ResolveComputeBufferFill(const ShaderComputeInputInfo& input, uint32_t group_x,
                              uint32_t group_y, uint32_t group_z, uint32_t mode,
                              ShaderBufferResource& resolved_descriptor, uint32_t& resolved_clear,
                              uint64_t& resolved_size) {
	const auto& resources = *input.stage.resources;
	const auto& fill      = resources.uniform_fill;
	if (fill.kind != ShaderRecompiler::IR::UniformFillKind::Buffer || !fill.uniform) {
		return false;
	}
	const auto element_size = fill.words * sizeof(uint32_t);
	const auto descriptor =
	    DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[fill.resource]);
	constexpr std::array formats {
	    Prospero::BufferFormat::k32UInt, Prospero::BufferFormat::k32_32UInt,
	    Prospero::BufferFormat::k32_32_32UInt, Prospero::BufferFormat::k32_32_32_32UInt};
	if (descriptor.Stride() != element_size || descriptor.Format() != formats[fill.words - 1] ||
	    descriptor.SwizzleEnabled() || descriptor.IndexStride() != 0 || descriptor.AddTid() ||
	    descriptor.Base48() == 0) {
		return false;
	}
	if (input.threads_num[0] == 0 || input.threads_num[0] != fill.group_stride[0] ||
	    input.threads_num[1] != 1 || input.threads_num[2] != 1 || group_x == 0 || group_y != 1 ||
	    group_z != 1 || mode != (input.dispatch_thread_dimensions ? 0x61u : 0x41u)) {
		return false;
	}
	const uint64_t invocations = input.dispatch_thread_dimensions
	                                 ? group_x
	                                 : static_cast<uint64_t>(group_x) * input.threads_num[0];
	const auto     size        = descriptor.GetSize();
	if (invocations != descriptor.NumRecords() || size == 0 || size > UINT32_MAX ||
	    (input.dispatch_thread_dimensions &&
	     (group_x % input.threads_num[0] != 0 || input.dispatch_threads_num[0] != group_x ||
	      input.dispatch_threads_num[1] != 1 || input.dispatch_threads_num[2] != 1))) {
		return false;
	}
	if (!FillSourcesDisjoint(resources.buffers, {descriptor.Base48(), size}, fill.resource))
		return false;
	resolved_descriptor = descriptor;
	resolved_clear      = fill.value;
	resolved_size       = size;
	return true;
}

// A proven uniform fill that launches fewer threads than its buffer has records writes only the
// first `invocations` elements (thread i writes element i; the hardware launches no more). The title
// fills 0x88 bytes of a 0x400-byte V# (cs 7e80065d6f78525b) whose tail holds a SET_UCONFIG_REG_INDIRECT
// pair the CP reads next frame: marking the whole V# as GPU-written made that read fault and drain
// the GPU, ~8 ms a frame in the fight. Returns the written size, or 0 when the whole binding counts.
// KYTY_FILL_WRITE_EXACT=0 marks the whole binding as before.
static uint64_t PartialFillWriteSize(const ShaderComputeInputInfo& input, uint32_t group_x,
                                     uint32_t group_y, uint32_t group_z, uint32_t mode) {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_FILL_WRITE_EXACT");
		return text == nullptr || text[0] != '0';
	}();
	const auto& resources = *input.stage.resources;
	const auto& fill      = resources.uniform_fill;
	if (!enabled || fill.kind != ShaderRecompiler::IR::UniformFillKind::Buffer || !fill.uniform ||
	    fill.words == 0 || fill.words > 4) {
		return 0;
	}
	const auto element_size = fill.words * sizeof(uint32_t);
	const auto descriptor   = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[fill.resource]);
	constexpr std::array formats {
	    Prospero::BufferFormat::k32UInt, Prospero::BufferFormat::k32_32UInt,
	    Prospero::BufferFormat::k32_32_32UInt, Prospero::BufferFormat::k32_32_32_32UInt};
	// Stride 0 (what the title actually binds: records=1024, size 0x400): every thread's element index
	// times the stride is 0, so all of them store the one element at the base; num_records is then
	// a byte bound, checked against offset 0.
	if (descriptor.Stride() == 0 && descriptor.Format() == formats[fill.words - 1] &&
	    !descriptor.SwizzleEnabled() && descriptor.IndexStride() == 0 && !descriptor.AddTid() &&
	    descriptor.Base48() != 0 && descriptor.NumRecords() >= element_size &&
	    descriptor.GetSize() > element_size) {
		return element_size;
	}
	if (descriptor.Stride() != element_size || descriptor.Format() != formats[fill.words - 1] ||
	    descriptor.SwizzleEnabled() || descriptor.IndexStride() != 0 || descriptor.AddTid() ||
	    descriptor.Base48() == 0) {
		return 0;
	}
	if (input.threads_num[0] == 0 || input.threads_num[0] != fill.group_stride[0] ||
	    input.threads_num[1] != 1 || input.threads_num[2] != 1 || group_x == 0 || group_y != 1 ||
	    group_z != 1 || mode != (input.dispatch_thread_dimensions ? 0x61u : 0x41u)) {
		return 0;
	}
	if (input.dispatch_thread_dimensions &&
	    (input.dispatch_threads_num[0] != group_x || input.dispatch_threads_num[1] != 1 ||
	     input.dispatch_threads_num[2] != 1)) {
		return 0;
	}
	const uint64_t invocations = input.dispatch_thread_dimensions
	                                 ? group_x
	                                 : static_cast<uint64_t>(group_x) * input.threads_num[0];
	if (invocations >= descriptor.NumRecords()) {
		return 0;
	}
	return invocations * element_size;
}

// DCC comp-to-single clear (GFX10+): the game sets every DCC key of a color surface to 0x10
// ("the block's color is stored in the image") and then writes the clear color into the first
// element of every 256-byte block, one thread per block. The hardware then reads the whole block
// as that color; the host keeps no DCC, so only one texel in 64 got the color. Ghost of Yotei
// clears its motion vectors to NaN this way ("no vector yet"), and the pass that fills in the
// camera motion only touches NaN pixels: without this, static geometry and the sky kept zero
// motion and TAA smeared buildings and characters behind every camera move.
bool RenderExecutor::TryConsumeComputeDccSingleClear(const ShaderComputeInputInfo& input,
                                                     CommandBuffer& command, uint32_t group_x,
                                                     uint32_t group_y, uint32_t group_z,
                                                     uint32_t mode) {
	constexpr uint32_t DccBlockBytes = 256;
	const auto&        resources     = *input.stage.resources;
	const auto&        fill          = resources.uniform_fill;
	if (fill.kind != ShaderRecompiler::IR::UniformFillKind::Buffer) {
		return false;
	}
	const auto descriptor =
	    DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[fill.resource]);
	const auto format = descriptor.Format();
	// One 32-bit element per block: the color of a 4-byte-per-texel surface.
	if (descriptor.Stride() != DccBlockBytes ||
	    (format != Prospero::BufferFormat::k32UInt && format != Prospero::BufferFormat::k32SInt &&
	     format != Prospero::BufferFormat::k32Float) ||
	    descriptor.DstSelX() != 4 || descriptor.SwizzleEnabled() || descriptor.IndexStride() != 0 ||
	    descriptor.AddTid() || descriptor.Base48() == 0) {
		return false;
	}
	if (input.threads_num[0] == 0 || input.threads_num[0] != fill.group_stride[0] ||
	    input.threads_num[1] != 1 || input.threads_num[2] != 1 || group_x == 0 || group_y != 1 ||
	    group_z != 1 || input.dispatch_thread_dimensions || mode != 0x41u) {
		return false;
	}
	const uint64_t invocations = static_cast<uint64_t>(group_x) * input.threads_num[0];
	const auto     size        = descriptor.GetSize();
	if (invocations != descriptor.NumRecords() || size == 0 || size > UINT32_MAX ||
	    !FillSourcesDisjoint(resources.buffers, {descriptor.Base48(), size}, fill.resource)) {
		return false;
	}
	auto& cache = command.GetContext().GetTextureCache();
	if (!cache.ClearImageFromBuffer(command, descriptor.Base48(), size, fill.value,
	                                sizeof(uint32_t))) {
		return false;
	}
	static std::atomic<uint32_t> logged {0};
	if (logged.fetch_add(1, std::memory_order_relaxed) < 16) {
		std::printf("DCC single clear: shader=%016" PRIx64 " addr=0x%012" PRIx64 " size=0x%" PRIx64
		            " color=0x%08" PRIx32 "\n",
		            input.stage.program->shader_hash, descriptor.Base48(), size, fill.value);
		std::fflush(stdout);
	}
	return true;
}

bool RenderExecutor::TryConsumeComputeImageClear(const ShaderComputeInputInfo& input,
                                                CommandBuffer& command, uint32_t group_x,
                                                uint32_t group_y, uint32_t group_z, uint32_t mode) {
	const auto& program   = *input.stage.program;
	const auto& resources = *input.stage.resources;
	const auto& fill      = resources.uniform_fill;
	auto&       cache     = command.GetContext().GetTextureCache();
	if (fill.kind == ShaderRecompiler::IR::UniformFillKind::Image) {
		if (!fill.uniform || mode != 0x41u || input.dispatch_thread_dimensions || fill.value > 255 ||
		    input.threads_num[2] != 1)
			return false;
		const auto  descriptor = DecodeNativeDescriptor<ShaderTextureResource>(resources.images[0]);
		const auto& resource   = program.info.images[0];
		if (descriptor.IsNull() || descriptor.Format() != Prospero::BufferFormat::k8UInt ||
		    descriptor.Type() != Prospero::ImageType::kColor2DArray || descriptor.MetaCompress() ||
		    descriptor.WriteCompress() || descriptor.BaseLevel() > descriptor.LastLevel() ||
		    descriptor.BaseLevel() > descriptor.MaxMip() ||
		    descriptor.BaseArray5() > descriptor.Depth() || descriptor.DstSelX() != 4)
			return false;
		const std::array extents {
		    std::max(1u, (descriptor.Width5() + 1u) >> descriptor.BaseLevel()),
		    std::max(1u, (descriptor.Height5() + 1u) >> descriptor.BaseLevel()),
		    descriptor.Depth() - descriptor.BaseArray5() + 1u};
		const std::array groups {group_x, group_y, group_z};
		for (uint32_t axis = 0; axis < 3; ++axis) {
			const uint64_t threads = input.threads_num[axis];
			// Guest image writes outside the descriptor dimensions are discarded. Only the
			// final workgroup may extend beyond the selected image view.
			if (threads == 0 || threads != fill.group_stride[axis] ||
			    groups[axis] != (extents[axis] + threads - 1) / threads ||
			    groups[axis] * threads > UINT32_MAX) return false;
		}
		const auto  binding     = ResolveTexture(resource, resources.images[0]);
		const auto& destination = binding.desc.info.data;
		if (!FillSourcesDisjoint(resources.buffers, destination)) return false;
		std::scoped_lock lock {cache.m_lock};
		const auto&      image = cache.GetImage(binding.image_id);
		const auto&      view  = binding.desc.view_info;
		if (image.backing.format != vk::Format::eD32SfloatS8Uint || image.info.samples != 1 ||
		    image.info.stencil != destination || view.base_level >= image.backing.mip_levels ||
		    view.base_layer >= image.backing.layers || view.layer_count != extents[2] ||
		    view.layer_count > image.backing.layers - view.base_layer ||
		    std::max(1u, image.info.extent.width >> view.base_level) != extents[0] ||
		    std::max(1u, image.info.extent.height >> view.base_level) != extents[1]) return false;
		const vk::ImageSubresourceRange range {vk::ImageAspectFlagBits::eStencil, view.base_level,
		                                       1, view.base_layer, view.layer_count};
		vk::ClearValue clear {};
		clear.depthStencil = vk::ClearDepthStencilValue {0.0f, fill.value};
		cache.ClearImage(command, binding.image_id, image.backing.format, range, clear);
		return true;
	}
	ShaderBufferResource descriptor;
	uint32_t             packed_clear = 0;
	uint64_t             size         = 0;
	if (!ResolveComputeBufferFill(input, group_x, group_y, group_z, mode, descriptor, packed_clear,
	                              size)) {
		return TryConsumeComputeDccSingleClear(input, command, group_x, group_y, group_z, mode);
	}
	if (!cache.ClearImageFromBuffer(command, descriptor.Base48(), size, packed_clear)) {
		return false;
	}
	static std::atomic<uint32_t> logged_clears {0};
	if (logged_clears.fetch_add(1, std::memory_order_relaxed) < 32) {
		LOGF("GraphicsRenderDispatchDirect: compute image clear shader=0x%016" PRIx64
		     " addr=0x%016" PRIx64 " size=0x%016" PRIx64 " value=0x%08" PRIx32 "\n",
		     input.stage.program->shader_hash, descriptor.Base48(), size, packed_clear);
	}
	return true;
}

// KYTY_DEBUG_DISPATCH_INPUTS=<shader hash>: prints that compute shader's inputs for its first 6
// dispatches and every 200th after: each buffer (base, size, whether the GPU wrote it, its first
// dwords as the CPU sees them) and the first flattened SRT constants, to find bad input data
// (e.g. a loop count).
extern std::atomic<uint64_t> g_debug_submission_seq;
extern std::atomic<uint32_t> g_debug_submission_queue;
extern uint64_t              g_debug_cp_indirect_args;
// The current dispatch's group counts (direct) or arguments address (indirect), for the print.
static uint32_t s_debug_groups[3] {};
static uint64_t s_debug_args = 0;

// KYTY_DEBUG_DISPATCH_REPEAT=1: how often a direct dispatch's materialized inputs (user data,
// descriptors, flattened SRT) equal those of the previous dispatch of the same shader, every 5 s:
// the ceiling of a cross-dispatch program/resource memo.
static void NoteDispatchRepeat(uint64_t shader_hash, const ShaderRecompiler::IR::ResourceSnapshot& snapshot) {
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_DISPATCH_REPEAT") != nullptr;
	if (!enabled) [[likely]] {
		return;
	}
	const auto hash_of = [](const auto& values) {
		return values.empty() ? uint64_t {0}
		                      : XXH3_64bits(values.data(), values.size() * sizeof(values[0]));
	};
	const uint64_t user = hash_of(snapshot.user_data);
	const uint64_t all  = user ^ (hash_of(snapshot.buffers) * 3u) ^ (hash_of(snapshot.images) * 5u) ^
	                     (hash_of(snapshot.samplers) * 7u) ^ (hash_of(snapshot.flattened_srt) * 11u);
	static std::unordered_map<uint64_t, std::pair<uint64_t, uint64_t>> last;
	static uint64_t total = 0, same_user = 0, same_all = 0;
	static auto     start = std::chrono::steady_clock::now();
	auto [entry, inserted] = last.try_emplace(shader_hash, user, all);
	total++;
	if (!inserted) {
		same_user += entry->second.first == user ? 1u : 0u;
		same_all += entry->second.second == all ? 1u : 0u;
		entry->second = {user, all};
	}
	if (std::chrono::steady_clock::now() - start >= std::chrono::seconds(5)) {
		std::printf("dispatch-repeat: %" PRIu64 " dispatches, same user data %.1f %%, same inputs %.1f %%, "
		            "%zu shaders\n",
		            total, 100.0 * static_cast<double>(same_user) / static_cast<double>(std::max<uint64_t>(total, 1)),
		            100.0 * static_cast<double>(same_all) / static_cast<double>(std::max<uint64_t>(total, 1)),
		            last.size());
		std::fflush(stdout);
		total = same_user = same_all = 0;
		start = std::chrono::steady_clock::now();
	}
}

// KYTY_DEBUG_BVH_DUMP=1 (with KYTY_DEBUG_DISPATCH_INPUTS=5f131363b01fe111 and its _FILE window): the whole
// ray tracing tree that dispatch reads, walked from the top as a ray would, once per window, to
// _dispatch_dumps\bvh_<seq>.bin. Records: u64 tree base, u32 node, u32 parent, u32 bytes, bytes.
// lab\rework\menu\bvhstat.py reads them. Drains the GPU; diagnosis only.
static void DebugDumpBvh(RenderContext& context, const ShaderRecompiler::IR::ResourceSnapshot& snapshot, uint64_t seq) {
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_BVH_DUMP") != nullptr;
	if (!enabled || snapshot.flattened_srt.size() <= 101) {
		return;
	}
	const auto&    srt  = snapshot.flattened_srt;
	const uint64_t tlas = ((srt[48] | (uint64_t {srt[49]} << 32u)) + (srt[63] | (uint64_t {srt[64]} << 32u))) & 0xffffffffffffull;
	const uint32_t root = snapshot.flattened_srt[101];
	// The card's own bytes: shader writes by address are not in the CPU copy.
	constexpr uint64_t                                 Page  = BufferCache::CACHING_PAGESIZE;
	constexpr uint64_t                                 Chunk = 1u << 20u;
	std::unordered_set<uint64_t>                       chunks;
	std::unordered_map<uint64_t, std::vector<uint8_t>> pages;
	const auto read = [&](uint64_t address, void* out, uint64_t size) {
		for (uint64_t done = 0; done < size;) {
			const uint64_t at   = address + done;
			const uint64_t page = at & ~(Page - 1u);
			if (chunks.insert(at & ~(Chunk - 1u)).second) {
				const std::array<std::pair<uint64_t, uint64_t>, 1> range {{{at & ~(Chunk - 1u), Chunk}}};
				const auto           list = context.GetBufferCache().DebugCollectMappedPages(range);
				std::vector<uint8_t> raw;
				context.GetBufferCache().DebugReadGuestPages(list, raw);
				for (size_t k = 0; k < list.size() && (k + 1) * Page <= raw.size(); k++) {
					pages.emplace(list[k], std::vector<uint8_t>(raw.begin() + static_cast<ptrdiff_t>(k * Page),
					                                            raw.begin() + static_cast<ptrdiff_t>((k + 1) * Page)));
				}
			}
			const auto found = pages.find(page);
			if (found == pages.end()) {
				return false;
			}
			const uint64_t part = std::min(size - done, page + Page - at);
			std::memcpy(static_cast<uint8_t*>(out) + done, found->second.data() + (at - page), part);
			done += part;
		}
		return true;
	};
	std::filesystem::create_directories("_dispatch_dumps");
	std::FILE* file = std::fopen(fmt::format("_dispatch_dumps/bvh_{:05}.bin", seq).c_str(), "wb");
	if (file == nullptr) {
		return;
	}
	struct Item {
		uint64_t base;
		uint32_t node;
		uint32_t parent;
	};
	std::vector<Item>                                work {{tlas, root, 0xffffffffu}};
	std::unordered_map<uint64_t, std::unordered_set<uint32_t>> seen;
	uint64_t                                         nodes = 0, unreadable = 0, repeated = 0;
	constexpr uint64_t                               Limit = 8u << 20u;
	for (size_t i = 0; i < work.size() && nodes < Limit; i++) {
		const auto     item = work[i];
		const uint32_t kind = item.node & 7u;
		if (item.node == 0xffffffffu || kind == 7u) {
			continue;
		}
		if (!seen[item.base].insert(item.node).second) {
			repeated++;
			continue;
		}
		const uint32_t          size = kind == 2u ? 256u : (kind == 3u || kind == 5u) ? 128u : 64u;
		std::array<uint32_t, 64> w {};
		if (!read(item.base + (uint64_t {item.node >> 3u} << 6u), w.data(), size)) {
			unreadable++;
			continue;
		}
		nodes++;
		std::fwrite(&item.base, 8, 1, file);
		std::fwrite(&item.node, 4, 1, file);
		std::fwrite(&item.parent, 4, 1, file);
		std::fwrite(&size, 4, 1, file);
		std::fwrite(w.data(), 1, size, file);
		if (kind == 6u) { // instance: the tree below it, unless its mask is empty
			if ((w[15] >> 24u) != 0u) {
				const uint64_t base = ((uint64_t {w[13] & 0x3fffffu} << 32u) | w[12]) << 3u;
				work.push_back({base & 0xffffffffffffull, w[14], item.node});
			}
		} else if (kind == 2u || kind == 5u) {
			for (uint32_t half = 0; half < size / 128u; half++) {
				for (uint32_t c = 0; c < 4u; c++) {
					work.push_back({item.base, w[half * 32u + c], item.node});
				}
			}
		} else if (kind == 3u || kind == 4u) {
			for (uint32_t half = 0; half < size / 64u; half++) {
				const uint32_t* d    = w.data() + half * 16u;
				const auto      bits = [d](uint32_t offset, uint32_t width) {
					const uint64_t pair = d[offset / 32u] | (uint64_t {d[offset / 32u + 1u]} << 32u);
					return static_cast<uint32_t>(pair >> (offset % 32u)) & ((1u << width) - 1u);
				};
				uint32_t next = d[0] & 0x1fffffffu;
				for (uint32_t c = 0; c < 4u; c++) {
					const uint32_t child = bits(29u + c * 3u, 3u);
					const uint32_t flags = bits(41u + c * 4u, c == 3u ? 3u : 4u);
					if (child != 2u && (flags & 3u) != 3u) {
						work.push_back({item.base, (next << 3u) | child, item.node});
					}
					next += child == 3u || child == 6u ? 2u : 1u;
				}
			}
		}
	}
	std::fclose(file);
	std::printf("bvh-dump: seq=%" PRIu64 " top=0x%" PRIx64 " root=0x%x trees=%zu nodes=%" PRIu64 " repeated=%" PRIu64
	            " unreadable=%" PRIu64 "\n", seq, tlas, root, seen.size(), nodes, repeated, unreadable);
	std::fflush(stdout);
}

static void DebugDumpDispatchInputs(RenderContext& context, const ShaderStageRuntime& stage) {
	// Several hashes may be given, separated by commas; each has its own count.
	static const std::vector<uint64_t> hashes = [] {
		std::vector<uint64_t> list;
		const char*           text = KYTY_GETENV("KYTY_DEBUG_DISPATCH_INPUTS");
		while (text != nullptr && *text != 0) {
			char* end = nullptr;
			if (const auto value = std::strtoull(text, &end, 16); value != 0) list.push_back(value);
			if (end == text) break;
			text = (*end == ',') ? end + 1 : end;
		}
		return list;
	}();
	if (hashes.empty()) [[likely]] {
		return;
	}
	const auto found = std::ranges::find(hashes, stage.program->shader_hash);
	if (found == hashes.end()) {
		return;
	}
	const auto hash = *found;
	// KYTY_DEBUG_DISPATCH_INPUTS_FILE=<flag>: a time window instead of the first dispatches. When the
	// flag file appears (checked every 50 ms) it is deleted and a window of
	// KYTY_DEBUG_DISPATCH_INPUTS_WINDOW_MS (default 4000) opens: every watched dispatch in it is
	// printed and, with _SAVE (+_READBACK), saved as _dispatch_dumps\<seq>_<hash>_b<i>.bin in
	// dispatch order (seq). Finds the first dispatch whose input is broken in a one-off build that a
	// timed capture misses (the title in Pro mode: LBVH key sort at the hub load).
	static const char* const window_flag = KYTY_GETENV("KYTY_DEBUG_DISPATCH_INPUTS_FILE");
	static std::atomic<uint64_t> window_seq {0};
	uint64_t seq = 0;
	if (window_flag != nullptr) {
		static const int64_t window_ms = [] {
			const char* text = KYTY_GETENV("KYTY_DEBUG_DISPATCH_INPUTS_WINDOW_MS");
			return text != nullptr ? std::strtoll(text, nullptr, 10) : 4000ll;
		}();
		static std::atomic<int64_t> window_end {0};
		static std::atomic<int64_t> next_check {0};
		const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
		                     std::chrono::steady_clock::now().time_since_epoch())
		                     .count();
		if (now >= next_check.load(std::memory_order_relaxed)) {
			next_check.store(now + 50, std::memory_order_relaxed);
			std::error_code error;
			if (std::filesystem::exists(window_flag, error)) {
				std::filesystem::remove(window_flag, error);
				window_end.store(now + window_ms, std::memory_order_relaxed);
				std::printf("dispatch-inputs: window open for %lld ms\n", static_cast<long long>(window_ms));
				std::fflush(stdout);
			}
		}
		if (now >= window_end.load(std::memory_order_relaxed)) {
			return;
		}
		seq = window_seq.fetch_add(1, std::memory_order_relaxed);
	}
	static std::array<uint64_t, 16> counts {};
	const auto index = counts[static_cast<size_t>(found - hashes.begin()) % counts.size()]++;
	// KYTY_DEBUG_DISPATCH_INPUTS_ALL=1: every dispatch (shaders that run rarely, e.g. The title b092a36d).
	// Unprinted dispatches read nothing: each read of a GPU-written buffer drains the GPU (8 a
	// dispatch for 11699e14 cost a fight ~20 fps, 20261204_203847_perf_warps.log).
	static const bool all = KYTY_GETENV("KYTY_DEBUG_DISPATCH_INPUTS_ALL") != nullptr;
	if (!all && window_flag == nullptr && index >= 40 && index % 200 != 0) {
		return;
	}
	if (hash == 0x5f131363b01fe111ull && window_flag != nullptr && index % 12 == 0) {
		DebugDumpBvh(context, *stage.resources, seq);
	}
	const auto& snapshot = *stage.resources;
	const auto& info     = stage.program->info;
	std::string text     = fmt::format("dispatch-inputs: cs {:016x} #{} buffers={} flattened={} queue={} "
	                                   "submission={} seq={}\n",
	                                   hash, index, snapshot.buffers.size(),
	                                   snapshot.flattened_srt.size(),
	                                   g_debug_submission_queue.load(std::memory_order_relaxed),
	                                   g_debug_submission_seq.load(std::memory_order_relaxed), seq);
	{
		// Where the group counts come from: the CP's read (direct, or an indirect one the CP turned
		// into a direct one) or the GPU's (indirect). "cpu" = the bytes the CP saw, "gpu" = after a
		// readback of GPU-written bytes, "dirty" = the GPU wrote them and the CPU copy may be stale.
		const uint64_t args = s_debug_args != 0 ? s_debug_args : g_debug_cp_indirect_args;
		text += fmt::format("  groups={}x{}x{} source={}", s_debug_groups[0], s_debug_groups[1],
		                    s_debug_groups[2],
		                    s_debug_args != 0 ? "indirect" : (args != 0 ? "cp-indirect" : "direct"));
		if (args != 0) {
			uint32_t   cpu[3] {};
			uint32_t   gpu[3] {};
			const bool dirty = context.GetBufferCache().HasGpuDirtyBytes(args, sizeof(cpu));
			LibKernel::Memory::TryReadBacking(args, cpu, sizeof(cpu));
			context.GetBufferCache().ReadMemory(args, sizeof(gpu), false);
			LibKernel::Memory::TryReadBacking(args, gpu, sizeof(gpu));
			text += fmt::format(" args=0x{:x} dirty={} cpu={}x{}x{} gpu={}x{}x{}", args,
			                    dirty ? 1 : 0, cpu[0], cpu[1], cpu[2], gpu[0], gpu[1], gpu[2]);
		}
		text += "\n";
	}
	for (size_t i = 0; i < snapshot.buffers.size(); i++) {
		if (snapshot.buffers[i].dword_count < 4) {
			continue;
		}
		const auto descriptor = DecodeNativeDescriptor<ShaderBufferResource>(snapshot.buffers[i]);
		const auto base       = descriptor.Base48();
		const auto size       = descriptor.GetSize();
		std::string words;
		for (uint64_t w = 0; base != 0 && w < std::min<uint64_t>(size / 4, 16); w++) {
			uint32_t value = 0;
			std::memcpy(&value, reinterpret_cast<const void*>(base + w * 4), sizeof(value));
			words += fmt::format(" {:08x}", value);
		}
		// The largest dword of a scalar-read buffer up to 8 MiB (loop bounds: a garbage count is a
		// GPU hang, the title cs 2ef93a49).
		if (base != 0 && i < info.buffers.size() && info.buffers[i].scalar && size <= (8u << 20)) {
			uint32_t max_value = 0;
			uint64_t big       = 0;
			for (uint64_t w = 0; w < size / 4; w++) {
				uint32_t value = 0;
				std::memcpy(&value, reinterpret_cast<const void*>(base + w * 4), sizeof(value));
				max_value = std::max(max_value, value);
				big += value >= 0x100000u ? 1u : 0u;
			}
			words += fmt::format(" | max={:#x} >=0x100000:{}", max_value, big);
		}
		const bool gpu = base != 0 && size != 0 &&
		                 context.GetBufferCache().IsRegionGpuModified(base, std::min<uint64_t>(size, 64));
		// The whole range's write state (LabelWriteFlags): 1 tracker GPU-modified, 2 GPU-dirty bytes,
		// 4 GPU-written ranges, 8 download in flight, 16 an image over it.
		const uint32_t state =
		    base != 0 && size != 0 ? context.GetBufferCache().LabelWriteFlags(base, size) : 0u;
		text += fmt::format("  buffer {} first_use_pc=0x{:x} scalar={} written={} base=0x{:x} "
		                    "size=0x{:x} gpu={} state={:x}:{}\n",
		                    i, i < info.buffers.size() ? info.buffers[i].first_use_pc : 0,
		                    i < info.buffers.size() && info.buffers[i].scalar ? 1 : 0,
		                    i < info.buffers.size() && info.buffers[i].written ? 1 : 0, base, size,
		                    gpu ? 1 : 0, state, words);
		// NaN dwords over the whole buffer (read like the words above), and the first ones as float3
		// element indices: where does a NaN state enter (the title cloth)?
		// KYTY_DEBUG_DISPATCH_INPUTS_BIG_MIB=<n>: buffers over 1 MiB, up to n MiB, are read (and saved)
		// too, at dispatches #0, #1 and every 2000th only (the cloth's 25 MiB table, the hair's 36 MiB
		// outputs): a 2-minute fight stays near 1 GB of dumps.
		static const uint64_t big_limit = [] {
			const char* value = KYTY_GETENV("KYTY_DEBUG_DISPATCH_INPUTS_BIG_MIB");
			return value != nullptr ? std::strtoull(value, nullptr, 10) << 20u : uint64_t {0};
		}();
		const uint64_t read_limit = (index < 2 || index % 2000 == 0) ? std::max<uint64_t>(big_limit, 1u << 20) : (1u << 20);
		if (base != 0 && size >= 4 && size <= read_limit) {
			// KYTY_DEBUG_DISPATCH_INPUTS_READBACK=1: take the GPU's bytes first (a drain per buffer),
			// so the counts are the GPU state at this dispatch, not the CPU copy.
			static const bool readback = KYTY_GETENV("KYTY_DEBUG_DISPATCH_INPUTS_READBACK") != nullptr;
			if (readback) {
				context.GetBufferCache().ReadMemory(base, size, false);
			}
			uint32_t              nan_count = 0;
			std::string           first;
			std::vector<uint32_t> data(size / 4);
			std::memcpy(data.data(), reinterpret_cast<const void*>(base), data.size() * 4);
			// KYTY_DEBUG_DISPATCH_INPUTS_SAVE=1 (with _READBACK): the whole buffer to
			// _dispatch_dumps\<hash>_<n>_b<i>.bin, the first 24 dispatches of each shader and every
			// 200th after (offline checks of a whole structure, e.g. the sort order of the title's PS5
			// Pro LBVH keys; the cloth's inputs across a whole fight). Without _READBACK it saves the
			// CPU copy and drains nothing.
			static const bool save = KYTY_GETENV("KYTY_DEBUG_DISPATCH_INPUTS_SAVE") != nullptr;
			if (save && (window_flag != nullptr ? seq < 6000 : index < 24 || index % 200 == 0)) {
				std::filesystem::create_directories("_dispatch_dumps");
				const auto path =
				    window_flag != nullptr
				        ? fmt::format("_dispatch_dumps/{:05}_{:016x}_b{}.bin", seq, hash, i)
				        : fmt::format("_dispatch_dumps/{:016x}_{}_b{}.bin", hash, index, i);
				if (FILE* file = std::fopen(path.c_str(), "wb"); file != nullptr) {
					std::fwrite(data.data(), 4, data.size(), file);
					std::fclose(file);
				}
			}
			for (size_t w = 0; w < data.size(); w++) {
				if ((data[w] & 0x7f800000u) == 0x7f800000u && (data[w] & 0x7fffffu) != 0) {
					if (nan_count++ < 8) {
						first += fmt::format(" {}", w / 3);
					}
				}
			}
			if (nan_count != 0) {
				text += fmt::format("  buffer {} nan dwords {} of {}, first float3 elements{}\n", i,
				                    nan_count, data.size(), first);
			}
		}
	}
	// KYTY_DEBUG_DISPATCH_PROBE=s<n>+<table offset>:<byte offset> (hex offsets): follows the
	// 64-bit pointer in user data SGPRs n, n+1 to the buffer descriptor at the table offset and
	// reads the dword at the byte offset in that buffer, as an S_BUFFER_LOAD would.
	if (const char* probe = KYTY_GETENV("KYTY_DEBUG_DISPATCH_PROBE"); probe != nullptr) {
		unsigned sgpr = 0, table = 0, byte = 0;
		if (std::sscanf(probe, "s%u+%x:%x", &sgpr, &table, &byte) == 3 &&
		    sgpr + 1 < snapshot.user_data.size()) {
			const uint64_t pointer = snapshot.user_data[sgpr] |
			                         (uint64_t {snapshot.user_data[sgpr + 1]} << 32u);
			ShaderBufferResource descriptor {};
			std::memcpy(&descriptor, reinterpret_cast<const void*>(pointer + table),
			            sizeof(descriptor));
			const auto base = descriptor.Base48();
			uint32_t   word = 0;
			if (base != 0) {
				std::memcpy(&word, reinterpret_cast<const void*>(base + byte), sizeof(word));
			}
			const bool table_gpu = context.GetBufferCache().IsRegionGpuModified(pointer + table, 16);
			const bool word_gpu  = base != 0 && context.GetBufferCache().IsRegionGpuModified(base + byte, 4);
			text += fmt::format("  probe s{}+0x{:x}:0x{:x}: table=0x{:x} (gpu {}) buffer base=0x{:x} "
			                    "size=0x{:x} word=0x{:08x} ({}) (gpu {})\n",
			                    sgpr, table, byte, pointer, table_gpu ? 1 : 0, base,
			                    descriptor.GetSize(), word, word, word_gpu ? 1 : 0);
		}
	}
	text += "  flattened:";
	for (size_t w = 0; w < snapshot.flattened_srt.size(); w++) {
		text += fmt::format("{}{:08x}", w % 16 == 0 ? "\n   " : " ", snapshot.flattened_srt[w]);
	}
	text += "\n";
	// The last dispatch before a hang survives in its own file.
	if (std::FILE* file = std::fopen("_dispatch_inputs_last.txt", "wb"); file != nullptr) {
		std::fwrite(text.data(), 1, text.size(), file);
		std::fclose(file);
	}
	std::fwrite(text.data(), 1, text.size(), stdout);
	std::fflush(stdout);
}

// KYTY_DEBUG_BDA_CAPTURE=<16-hex hash>[,...] + KYTY_DEBUG_BDA_CAPTURE_EVERY=<n> (default 200):
// Captures BDA-only indirect compute dispatches (e.g. ba78160c39d50f77) into
// _dispatch_dumps\<hash>_<n>_{meta,in,out}.bin for offline verification in bdabench.
// Always captures dispatches #0 and #1, plus every Nth after. Zero cost when unset.
struct BdaDumpHeader {
	uint32_t magic;
	uint32_t version;
	uint64_t shader_hash;
	uint64_t dispatch_index;
	uint32_t page_size;
	uint32_t thread_dimensions;
	uint32_t indirect_args[3];
	uint32_t dispatch_groups[3];
	uint32_t local_size[3];
	uint32_t shader_data_count;
	uint32_t page_count;
	uint32_t reserved;
};

struct BdaCaptureState {
	bool                  active            = false;
	uint64_t              shader_hash       = 0;
	uint64_t              dispatch_index    = 0;
	uint32_t              thread_dimensions = 0;
	uint32_t              indirect_args[3]  = {};
	uint32_t              dispatch_groups[3] = {};
	uint32_t              local_size[3]     = {};
	std::vector<uint32_t> shader_data;
	std::vector<uint64_t> page_vaddrs;
	std::vector<uint8_t>  before_bytes;
};

static bool ShouldCaptureBdaDispatch(uint64_t hash, uint64_t& out_index) {
	static const std::vector<uint64_t> hashes = [] {
		std::vector<uint64_t> list;
		const char*           text = KYTY_GETENV("KYTY_DEBUG_BDA_CAPTURE");
		while (text != nullptr && *text != '\0') {
			char*      end   = nullptr;
			const auto value = std::strtoull(text, &end, 16);
			if (end == text) break;
			if (value != 0) list.push_back(value);
			text = (*end == ',') ? end + 1 : end;
		}
		return list;
	}();
	if (hashes.empty()) [[likely]] {
		return false;
	}
	const auto found = std::ranges::find(hashes, hash);
	if (found == hashes.end()) {
		return false;
	}
	static const uint64_t every = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_BDA_CAPTURE_EVERY");
		const auto  val  = text != nullptr ? std::strtoull(text, nullptr, 10) : 200ull;
		return val != 0 ? val : 200ull;
	}();
	static std::array<uint64_t, 16> counts {};
	const auto slot = static_cast<size_t>(found - hashes.begin()) % counts.size();
	out_index       = counts[slot]++;
	return out_index < 2u || (out_index % every) == 0u;
}

static void BeginBdaCapture(RenderContext& context, BdaCaptureState& cap,
                            const Buffer& args_buffer, uint64_t args_offset,
                            const StreamBuffer& records, uint64_t groups_slot,
                            const PreparedBindings& bindings, bool thread_dimensions,
                            uint32_t local_x, uint32_t local_y, uint32_t local_z) {
	auto& cache           = context.GetBufferCache();
	cap.thread_dimensions = thread_dimensions ? 1u : 0u;
	cap.local_size[0]     = local_x;
	cap.local_size[1]     = local_y;
	cap.local_size[2]     = local_z;

	// Flush & read exact GPU indirect arguments and (when thread_dimensions) converted group counts.
	cache.DebugReadVulkanBuffer(args_buffer.Handle(), args_offset, sizeof(cap.indirect_args),
	                            cap.indirect_args);
	if (thread_dimensions) {
		cache.DebugReadVulkanBuffer(records.Handle(), groups_slot, sizeof(cap.dispatch_groups),
		                            cap.dispatch_groups);
	} else {
		std::memcpy(cap.dispatch_groups, cap.indirect_args, sizeof(cap.dispatch_groups));
	}

	// Read the final GPU-side shader_data (includes thread extents patched by DispatchThreadGroups).
	const uint64_t sd_bytes = bindings.shader_data.size() * sizeof(uint32_t);
	cap.shader_data         = bindings.shader_data;
	if (bindings.shader_data_buffer.buffer != nullptr && sd_bytes > 0) {
		cache.DebugReadVulkanBuffer(bindings.shader_data_buffer.buffer,
		                            bindings.shader_data_buffer.offset, sd_bytes,
		                            cap.shader_data.data());
	}

	// Collect candidate guest ranges from shader_data pointers and BVH header descriptors.
	std::vector<std::pair<uint64_t, uint64_t>> ranges;
	auto add_owner = [&](uint64_t addr) {
		if (addr < 0x100000ull) return;
		const auto [base, size] = cache.DebugFindOwnerRange(addr);
		// Owners over 256 MiB are left out (a stray word pair can name a huge buffer); fault bits in
		// bdabench show any page that was needed.
		if (base != 0 && size != 0 && size <= (256ull << 20u)) {
			ranges.push_back({base, size});
		}
	};
	// Generic scan: any 64-bit guest pointer in shader_data (aligned or 48-bit masked).
	for (size_t i = 0; i + 1 < cap.shader_data.size(); ++i) {
		const uint64_t ptr = uint64_t {cap.shader_data[i]} |
		                     (uint64_t {cap.shader_data[i + 1] & 0xffffu} << 32u);
		add_owner(ptr);
	}
	// AS/BVH header inspection (s4:s5 in shader_data[0..1], e.g. ba78160c39d50f77).
	if (cap.shader_data.size() >= 2) {
		const uint64_t hdr_va = uint64_t {cap.shader_data[0]} |
		                        (uint64_t {cap.shader_data[1] & 0xffffu} << 32u);
		const uint64_t hdr_page = hdr_va & ~(BufferCache::CACHING_PAGESIZE - 1u);
		std::vector<uint64_t> hdr_pages = cache.DebugCollectMappedPages(
		    std::array<std::pair<uint64_t, uint64_t>, 1> {{{hdr_va, 256u}}});
		if (!hdr_pages.empty()) {
			std::vector<uint8_t> hdr_raw;
			cache.DebugReadGuestPages(hdr_pages, hdr_raw);
			const uint64_t off = hdr_va - hdr_page;
			if (off + 132u <= hdr_raw.size()) {
				uint32_t h[33] {};
				std::memcpy(h, hdr_raw.data() + off, sizeof(h));
				// "PSR_BVHL" total allocation size at header bytes 16..23.
				if (h[0] == 0x5f525350u && h[1] == 0x4c485642u) {
					const uint64_t total_sz = uint64_t {h[4]} | (uint64_t {h[5]} << 32u);
					if (total_sz >= 256u && total_sz <= (1ull << 30u)) {
						ranges.push_back({hdr_va, total_sz});
					}
				}
				// Explicit ba78160c V#1..V#4 + parent-link prefix (in case split across buffers).
				const uint64_t node_base = hdr_va + (uint64_t {h[8]} | (uint64_t {h[9]} << 32u));
				const uint64_t cnt_base  = hdr_va + (uint64_t {h[14]} | (uint64_t {h[15]} << 32u));
				const uint64_t wq_base   = hdr_va + (uint64_t {h[18]} | (uint64_t {h[19]} << 32u));
				const uint64_t node_sz   = uint64_t {h[22]} * 64ull;
				const uint64_t parent_sz = uint64_t {h[22]} * 4ull;
				const uint64_t cnt_sz    = uint64_t {h[29]} * 4ull;
				const uint64_t wq_sz     = uint64_t {h[32]};
				ranges.push_back({hdr_va, 256u});
				if (node_sz > 0 && node_sz <= (1ull << 30u)) {
					ranges.push_back({node_base, node_sz});
					if (node_base > parent_sz) {
						ranges.push_back({node_base - parent_sz, parent_sz});
					}
				}
				if (cnt_sz > 0 && cnt_sz <= (1ull << 28u)) ranges.push_back({cnt_base, cnt_sz});
				if (wq_sz > 0 && wq_sz <= (1ull << 28u)) ranges.push_back({wq_base, wq_sz});
			}
		}
	}

	cap.page_vaddrs = cache.DebugCollectMappedPages(ranges);
	cache.DebugReadGuestPages(cap.page_vaddrs, cap.before_bytes);
	cap.active = true;
}

static void FinishBdaCapture(RenderContext& context, const BdaCaptureState& cap) {
	if (!cap.active) {
		return;
	}
	auto&                cache = context.GetBufferCache();
	std::vector<uint8_t> after_bytes;
	cache.DebugReadGuestPages(cap.page_vaddrs, after_bytes);

	std::filesystem::create_directories("_dispatch_dumps");
	const auto prefix =
	    fmt::format("_dispatch_dumps/{:016x}_{}", cap.shader_hash, cap.dispatch_index);

	BdaDumpHeader hdr {};
	hdr.magic             = 0x42444131u; // 'BDA1'
	hdr.version           = 1u;
	hdr.shader_hash       = cap.shader_hash;
	hdr.dispatch_index    = cap.dispatch_index;
	hdr.page_size         = static_cast<uint32_t>(BufferCache::CACHING_PAGESIZE);
	hdr.thread_dimensions = cap.thread_dimensions;
	std::memcpy(hdr.indirect_args, cap.indirect_args, sizeof(hdr.indirect_args));
	std::memcpy(hdr.dispatch_groups, cap.dispatch_groups, sizeof(hdr.dispatch_groups));
	std::memcpy(hdr.local_size, cap.local_size, sizeof(hdr.local_size));
	hdr.shader_data_count = static_cast<uint32_t>(cap.shader_data.size());
	hdr.page_count        = static_cast<uint32_t>(cap.page_vaddrs.size());

	if (std::FILE* f = std::fopen((prefix + "_meta.bin").c_str(), "wb"); f != nullptr) {
		std::fwrite(&hdr, sizeof(hdr), 1, f);
		if (!cap.shader_data.empty()) {
			std::fwrite(cap.shader_data.data(), sizeof(uint32_t), cap.shader_data.size(), f);
		}
		if (!cap.page_vaddrs.empty()) {
			std::fwrite(cap.page_vaddrs.data(), sizeof(uint64_t), cap.page_vaddrs.size(), f);
		}
		std::fclose(f);
	}
	if (std::FILE* f = std::fopen((prefix + "_in.bin").c_str(), "wb"); f != nullptr) {
		if (!cap.before_bytes.empty()) {
			std::fwrite(cap.before_bytes.data(), 1, cap.before_bytes.size(), f);
		}
		std::fclose(f);
	}
	if (std::FILE* f = std::fopen((prefix + "_out.bin").c_str(), "wb"); f != nullptr) {
		if (!after_bytes.empty()) {
			std::fwrite(after_bytes.data(), 1, after_bytes.size(), f);
		}
		std::fclose(f);
	}
	std::printf("bda-capture: cs %016" PRIx64 " #%llu td=%u args=%ux%ux%u groups=%ux%ux%u "
	            "sdata=%zu pages=%zu (%.2f MiB)\n",
	            cap.shader_hash, static_cast<unsigned long long>(cap.dispatch_index),
	            cap.thread_dimensions, cap.indirect_args[0], cap.indirect_args[1],
	            cap.indirect_args[2], cap.dispatch_groups[0], cap.dispatch_groups[1],
	            cap.dispatch_groups[2], cap.shader_data.size(), cap.page_vaddrs.size(),
	            static_cast<double>(cap.before_bytes.size()) / (1024.0 * 1024.0));
	std::fflush(stdout);
}

// KYTY_DEBUG_BASE_CHANGE=<cs hash>[:<buffer index>],..: cheap enough to play with (the title headless
// opponent: the game moves a per-frame ping-pong state buffer and a fresh one must start zeroed). Acts
// only when a buffer (>= 4 KiB; with an index only that one) gets a base not among the last 16 distinct
// bases at that index (the two fighters alternate, constants come from a ring): first the write state
// the emulator keeps for the range, then one readback and the NaN count. The readback downloads only
// GPU-dirty bytes (into guest memory): with state=0 dirty=0 the "gpu" count is the CPU copy again.
// Every _EVERY-th dispatch (default 600) the same readback runs as a heartbeat and names the buffers
// that hold NaNs. A NaN here is an all-ones exponent with a non-zero mantissa; "qnan" counts only the
// canonical 0x7fc00000/0xffc00000 the GPU produces (negative integers are not NaNs).
static void DebugWatchBaseChanges(RenderContext& context, const ShaderStageRuntime& stage) {
	struct Watch {
		uint64_t hash  = 0;
		uint32_t index = UINT32_MAX;
	};
	static const std::vector<Watch> watches = [] {
		std::vector<Watch> list;
		const char*        text = KYTY_GETENV("KYTY_DEBUG_BASE_CHANGE");
		while (text != nullptr && *text != 0) {
			char*      end   = nullptr;
			const auto value = std::strtoull(text, &end, 16);
			if (end == text) break;
			Watch watch {.hash = value};
			if (*end == ':') {
				text        = end + 1;
				watch.index = static_cast<uint32_t>(std::strtoul(text, &end, 10));
			}
			if (value != 0) list.push_back(watch);
			text = (*end == ',') ? end + 1 : end;
		}
		return list;
	}();
	if (watches.empty()) [[likely]] {
		return;
	}
	const auto hash  = stage.program->shader_hash;
	const auto found = std::ranges::find(watches, hash, &Watch::hash);
	if (found == watches.end()) {
		return;
	}
	const auto only = found->index;
	// KYTY_DEBUG_BASE_CHANGE_WORDS=1 (the title hang cs b092a36d): buffers of any size, and every
	// heartbeat prints the first words of each watched buffer (a loop bound read from word 0 shows its
	// course before the GPU hangs on it).
	static const bool words_mode = KYTY_GETENV("KYTY_DEBUG_BASE_CHANGE_WORDS") != nullptr;
	static const uint64_t every = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_BASE_CHANGE_EVERY");
		const auto  value = text != nullptr ? std::strtoull(text, nullptr, 10) : 0ull;
		return value != 0 ? value : uint64_t {600};
	}();
	struct Seen {
		std::vector<std::array<uint64_t, 16>> bases;
		std::vector<uint32_t>                 next;
		uint64_t                              dispatches = 0;
	};
	static std::mutex                         mutex;
	static std::unordered_map<uint64_t, Seen> seen;
	std::scoped_lock                          lock(mutex);
	auto&                                     state = seen[hash];
	const auto&                               snapshot = *stage.resources;
	const auto&                               info     = stage.program->info;
	const uint64_t                            dispatch = state.dispatches++;
	const bool                                heartbeat = dispatch != 0 && dispatch % every == 0;
	if (state.bases.size() < snapshot.buffers.size()) {
		state.bases.resize(snapshot.buffers.size(), {});
		state.next.resize(snapshot.buffers.size(), 0);
	}
	const auto count_nans = [](uint64_t base, uint64_t size, uint32_t& nan, uint32_t& qnan) {
		nan  = 0;
		qnan = 0;
		std::vector<uint32_t> data(size / 4);
		std::memcpy(data.data(), reinterpret_cast<const void*>(base), data.size() * 4);
		for (const auto word: data) {
			nan += (word & 0x7f800000u) == 0x7f800000u && (word & 0x7fffffu) != 0 ? 1u : 0u;
			qnan += (word & 0x7fffffffu) == 0x7fc00000u ? 1u : 0u;
		}
	};
	std::string text;
	for (size_t i = 0; i < snapshot.buffers.size(); i++) {
		if (snapshot.buffers[i].dword_count < 4 || (only != UINT32_MAX && i != only)) {
			continue;
		}
		const auto descriptor = DecodeNativeDescriptor<ShaderBufferResource>(snapshot.buffers[i]);
		const auto base       = descriptor.Base48();
		const auto size       = std::min<uint64_t>(descriptor.GetSize(), 1u << 20);
		if (base == 0 || (size < 4096 && !words_mode)) {
			continue;
		}
		auto&      recent  = state.bases[i];
		const bool changed = std::ranges::find(recent, base) == recent.end();
		if (changed) {
			recent[state.next[i]++ % recent.size()] = base;
		}
		if (!changed && !heartbeat) {
			continue;
		}
		const bool written = i < info.buffers.size() && info.buffers[i].written;
		// The emulator's view before the readback changes it.
		const uint32_t flags = context.GetBufferCache().LabelWriteFlags(base, size);
		const bool     dirty = context.GetBufferCache().HasGpuDirtyBytes(base, size);
		uint32_t       cpu_nan = 0, cpu_qnan = 0;
		count_nans(base, size, cpu_nan, cpu_qnan);
		context.GetBufferCache().ReadMemory(base, size, false);
		uint32_t gpu_nan = 0, gpu_qnan = 0;
		count_nans(base, size, gpu_nan, gpu_qnan);
		if (!changed && gpu_nan == 0 && !words_mode) {
			continue;
		}
		uint32_t words[4] {};
		std::memcpy(words, reinterpret_cast<const void*>(base), std::min<uint64_t>(size, sizeof(words)));
		text += fmt::format("base-change: cs {:016x} #{} {} buffer {} written={} base=0x{:x} size=0x{:x} "
		                    "state={:x} dirty={} cpu nan={} qnan={} | gpu nan={} qnan={} of {}: "
		                    "{:08x} {:08x} {:08x} {:08x}\n",
		                    hash, dispatch, changed ? "new" : "beat", i, written ? 1 : 0, base, size, flags,
		                    dirty ? 1 : 0, cpu_nan, cpu_qnan, gpu_nan, gpu_qnan, size / 4, words[0], words[1],
		                    words[2], words[3]);
	}
	if (!text.empty()) {
		std::fwrite(text.data(), 1, text.size(), stdout);
		std::fflush(stdout);
	}
}

// An indirect dispatch whose group count is not checked against its LDS binding, once per shader.
static void NoteUncheckedLds(uint64_t shader_hash, uint64_t groups) {
	static std::array<uint64_t, 32> named {};
	static size_t                   count = 0;
	if (count == named.size() || std::find(named.begin(), named.begin() + count, shader_hash) != named.begin() + count) {
		return;
	}
	named[count++] = shader_hash;
	std::printf("lds-unchecked: indirect dispatch of %016" PRIx64 " with LDS, room for %" PRIu64
	            " groups, count not checked\n",
	            shader_hash, groups);
	std::fflush(stdout);
}

// The groups an indirect dispatch's LDS binding holds (UINT32_MAX: no LDS binding).
static uint32_t LdsGroups(const ShaderComputeInputInfo& input, const PreparedBindings& bindings) {
	const uint64_t group_bytes = uint64_t {input.lds_size_dwords} * sizeof(uint32_t);
	if (bindings.shared_memory.buffer == nullptr || group_bytes == 0) {
		return UINT32_MAX;
	}
	return static_cast<uint32_t>(std::min<uint64_t>(bindings.shared_memory.range / group_bytes, UINT32_MAX));
}

// `indirect`: the group counts are in GPU memory. Reading them made the GPU thread wait for the GPU
// (the title in Pro mode, 2026-10-30), so the binding takes as many groups' LDS as the buffer holds (LdsGroups);
// thread-count dispatches are cut down to that on the GPU (DispatchThreadGroups), the others are
// named once per shader (they would read and write LDS past the binding with more groups).
static void BindSharedMemory(RenderContext& context, ShaderComputeInputInfo& input,
                             PreparedBindings& bindings, bool indirect = false, bool groups_on_gpu = false) {
	if (ShaderRecompiler::IR::FindBinding(input.stage.program->bindings,
	        ShaderRecompiler::IR::DescriptorBindingKind::SharedMemory) == nullptr) {
		return;
	}
	auto& cache = context.GetBufferCache();
	// LDS has no contents to preserve between dispatches. The existing shader hazard
	// barriers also order other users of this GPU-only utility buffer.
	auto& storage = cache.GetUtilityBuffer(MemoryUsage::DeviceLocal);
	const auto limit = std::min<uint64_t>(storage.Size(),
	    context.GetGraphics().GetPhysicalDeviceProperties().limits.maxStorageBufferRange);
	uint64_t size = sizeof(uint32_t);
	if (indirect) {
		const uint64_t group_bytes = uint64_t {input.lds_size_dwords} * sizeof(uint32_t);
		EXIT_IF(group_bytes == 0 || group_bytes > limit);
		size = limit / group_bytes * group_bytes;
		if (!groups_on_gpu) {
			NoteUncheckedLds(input.stage.program->shader_hash, size / group_bytes);
		}
	} else if (std::ranges::find(input.workgroup_counts, 0u) == std::end(input.workgroup_counts)) {
		size = uint64_t {input.lds_size_dwords} * sizeof(uint32_t);
		EXIT_IF(size == 0 || size > limit);
		for (const auto count: input.workgroup_counts) {
			EXIT_IF(size > limit / count);
			size *= count;
		}
	}
	bindings.shared_memory = {storage.Handle(), 0, size};
}

// KYTY_INDIRECT_IN_CHAIN=1: an indirect dispatch that continues a compute chain records no barrier for
// its arguments while the last one still covers them (CommandBuffer::IndirectArgsVisible). That barrier
// (all earlier commands -> draw-indirect) made every chained dispatch wait for the previous one to
// finish: the title in Pro mode's 5429ea1e runs 14 indirect dispatches in a row per cycle, each ~100 us whatever its
// size (one workgroup's latency), 1.17 ms a fight frame (run bd1, RenderDoc rd1). The guest separated
// them by no flush or wait, so on the console they overlap too. KYTY_INDIRECT_IN_CHAIN_OFF_FILE=<path>:
// the barrier every time while that file exists (in-run A/B, FileSwitch).
static bool IndirectInChainOn() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_INDIRECT_IN_CHAIN");
		return text != nullptr && text[0] == '1';
	}();
	if (!enabled || !Portability::Allow(Portability::Switch::IndirectInChain)) {
		return false;
	}
	static FileSwitch off(KYTY_GETENV("KYTY_INDIRECT_IN_CHAIN_OFF_FILE"), "indirect-in-chain");
	return !off.Exists();
}

// KYTY_TC_IN_CHAIN=1 (cloud-35): skip DispatchThreadGroups pre-barrier when continuing a compute
// chain whose earlier thread-count pre-barrier already covers args_addr (no chain write to
// args_addr since, and no deferred guest flush pending).
static bool TcInChainOn() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_TC_IN_CHAIN");
		return text != nullptr && text[0] == '1';
	}();
	return enabled;
}

// KYTY_TC_BARRIER_NARROW=1 (cloud-35): narrow dispatch-indirect args barrier from eAllCommands
// to exact buffer-writing stages (excluding ROP color/depth, vertex-input, draw-indirect).
static bool TcBarrierNarrowOn() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_TC_BARRIER_NARROW");
		return text != nullptr && text[0] == '1';
	}();
	return enabled;
}

thread_local const CommandBuffer* t_tc_args_visible_buf = nullptr;

static void NoteTcInChain(bool skipped) {
	thread_local uint64_t                              skipped_count = 0;
	thread_local uint64_t                              emitted_count = 0;
	thread_local std::chrono::steady_clock::time_point next_print {};
	if (skipped) {
		skipped_count++;
	} else {
		emitted_count++;
	}
	const auto now = std::chrono::steady_clock::now();
	if (next_print == std::chrono::steady_clock::time_point {}) {
		next_print = now + std::chrono::seconds(5);
		return;
	}
	if (now >= next_print) {
		next_print = now + std::chrono::seconds(5);
		std::printf("tc-in-chain: skipped=%" PRIu64 " emitted=%" PRIu64 "\n", skipped_count,
		            emitted_count);
		std::fflush(stdout);
	}
}

static void NoteTcArgsNarrow() {
	thread_local uint64_t                              narrowed_count = 0;
	thread_local std::chrono::steady_clock::time_point next_print {};
	narrowed_count++;
	const auto now = std::chrono::steady_clock::now();
	if (next_print == std::chrono::steady_clock::time_point {}) {
		next_print = now + std::chrono::seconds(5);
		return;
	}
	if (now >= next_print) {
		next_print = now + std::chrono::seconds(5);
		std::printf("tc-barrier-narrow-args: narrowed=%" PRIu64 "\n", narrowed_count);
		std::fflush(stdout);
	}
}

// KYTY_THREADCOUNT_MERGE=1 (idle-01): the thread-count pass records on the chain handle (no
// compute-chain flush before it) and its widened first barrier replaces the dispatch's
// write-hazard barrier. KYTY_THREADCOUNT_MERGE_OFF_FILE: in-run A/B.
static bool ThreadCountMergeOn() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_THREADCOUNT_MERGE");
		return text != nullptr && text[0] == '1';
	}();
	if (!enabled || !Portability::Allow(Portability::Switch::ThreadCountMerge)) {
		return false;
	}
	static FileSwitch off(KYTY_GETENV("KYTY_THREADCOUNT_MERGE_OFF_FILE"), "threadcount-merge");
	return !off.Exists();
}

// KYTY_THREADCOUNT_BATCH=1 (cloud-21b rank 2): defer recording CommitBindings + dispatchIndirect for
// consecutive chained thread-count indirect dispatches so all DispatchThreadGroups conversions run
// first and the dispatches (e.g. 17x ba78160c, 17x 32fe50a1) launch back-to-back with no barriers
// between them. KYTY_THREADCOUNT_BATCH_OFF_FILE: in-run A/B.
static bool ThreadCountBatchEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_THREADCOUNT_BATCH");
		return text != nullptr && text[0] == '1';
	}();
	return enabled;
}

// The in-game menu's switch (only while KYTY_THREADCOUNT_BATCH=1): off wins over the A/B file.
static std::atomic<bool> g_tcbatch_menu_off {false};

bool ThreadCountBatchAvailable() noexcept {
	return ThreadCountBatchEnabled();
}

bool ThreadCountBatchMenuOn() noexcept {
	return ThreadCountBatchEnabled() && !g_tcbatch_menu_off.load(std::memory_order_acquire);
}

void SetThreadCountBatchMenuOn(bool on) noexcept {
	g_tcbatch_menu_off.store(!on, std::memory_order_release);
	std::printf("menu: thread-count batch %s\n", on ? "on" : "off");
	std::fflush(stdout);
}

static bool ThreadCountBatchOn() {
	if (!ThreadCountBatchMenuOn()) {
		return false;
	}
	static FileSwitch off(KYTY_GETENV("KYTY_THREADCOUNT_BATCH_OFF_FILE"), "threadcount-batch");
	return !off.Exists();
}

// KYTY_THREADCOUNT_BARRIER_COALESCE=1 (cloud-26): inside a deferred thread-count batch, emit the
// pre-conversion barrier only on the first conversion and one shared post-conversion barrier at
// FlushDeferredThreadCountDispatches instead of 2 barriers per conversion.
static bool ThreadCountBarrierCoalesceOn() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_THREADCOUNT_BARRIER_COALESCE");
		const bool  on   = text != nullptr && text[0] == '1';
		if (on) {
			std::printf("threadcount-barrier-coalesce: ON (KYTY_THREADCOUNT_BARRIER_COALESCE=1)\n");
			std::fflush(stdout);
		}
		return on;
	}();
	return enabled;
}

// cloud-21c: why deferred thread-count dispatches were flushed, printed every 50000 indirect
// dispatches while KYTY_THREADCOUNT_BATCH=1 (render thread only).
enum class TcFlushReason : uint8_t {
	Handle,
	Direct,
	NonThreadCount,
	ArgsOverlap,
	Untracked,
	GuestFlush,
	Other,
	Count,
};

struct TcBatchStats {
	uint64_t                                                         total                  = 0;
	uint64_t                                                         deferred               = 0;
	uint64_t                                                         not_deferred_untracked = 0;
	std::array<uint64_t, static_cast<size_t>(TcFlushReason::Count)> flushes {};
};
static TcBatchStats g_tc_batch_stats;

// Per shader: what happened to its thread-count dispatches ("deferred", or why not), top 12 printed
// with each threadcount-batch line as "threadcount-batch-shader: <hash> <outcome> <count>".
static std::map<std::pair<uint64_t, uintptr_t>, uint64_t> g_tc_batch_outcomes;

static void NoteTcBatchDispatch(bool deferred, bool not_deferred_untracked, uint64_t shader_hash,
                                const char* outcome) {
	static const bool configured = [] {
		const char* text = KYTY_GETENV("KYTY_THREADCOUNT_BATCH");
		return text != nullptr && text[0] == '1';
	}();
	if (!configured) {
		return;
	}
	g_tc_batch_stats.total++;
	if (outcome != nullptr) {
		g_tc_batch_outcomes[{shader_hash, reinterpret_cast<uintptr_t>(outcome)}]++;
	}
	g_tc_batch_stats.deferred += deferred ? 1u : 0u;
	g_tc_batch_stats.not_deferred_untracked += not_deferred_untracked ? 1u : 0u;
	if (g_tc_batch_stats.total % 50000u == 0u) {
		const auto&    f     = g_tc_batch_stats.flushes;
		const uint64_t total = f[0] + f[1] + f[2] + f[3] + f[4] + f[5] + f[6];
		std::printf("threadcount-batch: deferred %" PRIu64 " of %" PRIu64
		            " indirect dispatches (not deferred untracked %" PRIu64 "); flushes %" PRIu64
		            " (handle %" PRIu64 ", direct %" PRIu64 ", non-tc %" PRIu64 ", args-overlap %" PRIu64
		            ", untracked %" PRIu64 ", guest-flush %" PRIu64 ", other %" PRIu64 ")\n",
		            g_tc_batch_stats.deferred, g_tc_batch_stats.total, g_tc_batch_stats.not_deferred_untracked,
		            total, f[static_cast<size_t>(TcFlushReason::Handle)],
		            f[static_cast<size_t>(TcFlushReason::Direct)],
		            f[static_cast<size_t>(TcFlushReason::NonThreadCount)],
		            f[static_cast<size_t>(TcFlushReason::ArgsOverlap)],
		            f[static_cast<size_t>(TcFlushReason::Untracked)],
		            f[static_cast<size_t>(TcFlushReason::GuestFlush)],
		            f[static_cast<size_t>(TcFlushReason::Other)]);
		std::vector<std::pair<uint64_t, std::pair<uint64_t, uintptr_t>>> top;
		for (const auto& [key, count]: g_tc_batch_outcomes) {
			top.emplace_back(count, key);
		}
		std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
		for (size_t i = 0; i < top.size() && i < 12; i++) {
			std::printf("threadcount-batch-shader: %016" PRIx64 " %s %" PRIu64 "\n", top[i].second.first,
			            reinterpret_cast<const char*>(top[i].second.second), top[i].first);
		}
		std::fflush(stdout);
		g_tc_batch_stats = {};
		g_tc_batch_outcomes.clear();
	}
}

struct DeferredTcBatch {
	const CommandBuffer*                       owner             = nullptr;
	bool                                       flushing          = false;
	bool                                       need_post_barrier = false;
	bool                                       post_with_extent  = false;
	std::vector<std::pair<uint64_t, uint64_t>> writes;
	std::vector<Common::UniqueFunction<void>>  items;

	[[nodiscard]] bool OverlapsWrite(uint64_t addr, uint64_t size) const noexcept {
		const uint64_t end = addr + size;
		for (const auto& [b, e]: writes) {
			if (b < end && addr < e) {
				return true;
			}
		}
		return false;
	}
};
static DeferredTcBatch g_deferred_tc_batch;

static void FlushDeferredThreadCountDispatches(const CommandBuffer& buffer, TcFlushReason reason) {
	if (g_deferred_tc_batch.flushing || g_deferred_tc_batch.items.empty() ||
	    g_deferred_tc_batch.owner != &buffer) {
		return;
	}
	g_tc_batch_stats.flushes[static_cast<size_t>(reason)]++;
	g_deferred_tc_batch.flushing = true;
	auto items                   = std::move(g_deferred_tc_batch.items);
	const bool emit_post         = g_deferred_tc_batch.need_post_barrier;
	const bool post_extent       = g_deferred_tc_batch.post_with_extent;
	g_deferred_tc_batch.items.clear();
	g_deferred_tc_batch.writes.clear();
	g_deferred_tc_batch.owner = nullptr;
	g_deferred_tc_batch.need_post_barrier = false;
	g_deferred_tc_batch.post_with_extent  = false;
	if (emit_post) {
		DispatchThreadGroups::RecordPostBarrier(buffer.ChainHandle(), true, post_extent);
	}
	for (auto& fn: items) {
		fn();
	}
	g_deferred_tc_batch.flushing = false;
}

void FlushDeferredThreadCountDispatches(const CommandBuffer& buffer) {
	FlushDeferredThreadCountDispatches(buffer, TcFlushReason::Handle);
}

// cloud-21c: every guest range a deferred thread-count dispatch may write (host-evaluated linear
// buffers and resolved storage images, resolved as ChainDeps does). False when the shader can write
// memory the host cannot place (address writes, DMA, indirect-root or swizzled buffers, GDS,
// bindless or unresolved storage images, mismatched buffer counts): such a dispatch is not deferred.
// KYTY_THREADCOUNT_BATCH_TRUST_CHAIN=1: shaders whose writes the host cannot place (raw addresses,
// DMA, ...: ba78160c and 32fe50a1, the 17x chains) are deferred too; their placeable writes still
// count for the args-overlap check. On the console the command processor reads a dispatch's
// arguments without waiting for the dispatches before it, so a guest never lets one dispatch of a chain
// write a later one's arguments: it ends the chain first (flush or wait), and every chain end flushes
// the batch (guest-flush / Handle() / DispatchDirect / non-thread-count dispatch in the gate below).
static bool ThreadCountBatchTrustChain() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_THREADCOUNT_BATCH_TRUST_CHAIN");
		return text != nullptr && text[0] == '1';
	}();
	return enabled;
}

static bool CollectDeferredTcWrites(RenderContext& context, const ShaderStageRuntime& runtime,
                                    const PreparedBindings&                     bindings,
                                    std::vector<std::pair<uint64_t, uint64_t>>& out_writes,
                                    const char**                                why) {
	const auto& program   = *runtime.program;
	const auto& resources = *runtime.resources;
	*why = program.has_address_writes                                   ? "untracked:address-writes"
	       : program.info.uses_dma                                      ? "untracked:dma"
	       : resources.buffers.size() != program.info.buffers.size()    ? "untracked:buffer-count"
	       : bindings.gds.buffer != nullptr                              ? "untracked:gds"
	       : !bindings.bindless_images.empty()                           ? "untracked:bindless"
	                                                                     : nullptr;
	if (*why != nullptr) {
		return false;
	}
	for (size_t i = 0; i < program.info.buffers.size(); i++) {
		const auto& info = program.info.buffers[i];
		if (!info.written) {
			continue;
		}
		if (info.indirect_root != ShaderRecompiler::IR::BufferResource::NoIndirectBuffer) {
			*why = "untracked:indirect-root";
			return false;
		}
		const auto desc = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]);
		if (desc.SwizzleEnabled()) {
			*why = "untracked:swizzled";
			return false;
		}
		if (const uint64_t base = desc.Base48(), sz = desc.GetSize(); base != 0 && sz != 0) {
			out_writes.emplace_back(base, base + sz);
		}
	}
	auto& cache = context.GetTextureCache();
	for (size_t i = 0; i < program.info.images.size(); i++) {
		const auto& image = program.info.images[i];
		if (!image.written || image.resource_class != ShaderRecompiler::IR::ImageResourceClass::Storage) {
			continue;
		}
		if (i >= bindings.image_sources.size()) {
			*why = "untracked:image-no-source";
			return false;
		}
		const auto& source = bindings.image_sources[i];
		if (source.null_image) {
			continue;
		}
		const ImageId id = source.found ? source.found
		                   : i < bindings.images.size() ? bindings.images[i].image_id
		                                                : ImageId {};
		if (!id) {
			*why = "untracked:image-no-id";
			return false;
		}
		const auto* cached = cache.PeekImage(id);
		if (cached == nullptr || cached->info.data.address == 0 || cached->info.data.size == 0) {
			*why = "untracked:image-not-cached";
			return false;
		}
		out_writes.emplace_back(cached->info.data.address, cached->info.data.address + cached->info.data.size);
	}
	return true;
}

// Why indirect dispatches kept their argument barrier (KYTY_INDIRECT_IN_CHAIN), printed every 50000.
enum class InChain { Skipped, ThreadCounts, NotChained, Off, NotCovered, Count };
static uint64_t g_chain_unplaced_writes = 0; // Chained dispatches with writes the host cannot place.

static void NoteIndirectInChain(InChain reason) {
	static std::array<uint64_t, static_cast<size_t>(InChain::Count)> counts {};
	static uint64_t                                                   total = 0;
	total++;
	counts[static_cast<size_t>(reason)]++;
	if (total % 50000u == 0u && KYTY_GETENV("KYTY_INDIRECT_IN_CHAIN") != nullptr) {
		std::printf("indirect-in-chain: argument barrier left out for %" PRIu64 " of %" PRIu64
		            " indirect dispatches (kept: thread counts %" PRIu64 ", not chained %" PRIu64
		            ", switch off %" PRIu64 ", no covering barrier or overlap %" PRIu64
		            "); chained dispatches with unplaced writes %" PRIu64 "\n",
		            counts[0], total, counts[1], counts[2], counts[3], counts[4],
		            g_chain_unplaced_writes);
		std::fflush(stdout);
		counts                  = {};
		total                   = 0;
		g_chain_unplaced_writes = 0;
	}
}

// What a chained dispatch writes, for the argument check of the dispatches after it: the ranges of its
// written host-evaluated buffer descriptors. Writes the host cannot place (GPU-selected V#s, address
// writes, DMA, storage images, swizzled buffers) are only counted: as on the console, where the command
// processor reads a dispatch's arguments without waiting for the dispatches before it, a guest whose
// dispatch writes the next one's arguments separates them by a flush or wait, which ends the chain.
static void NoteChainWrites(const CommandBuffer& buffer, const ShaderStageRuntime& runtime) {
	const auto& program   = *runtime.program;
	const auto& resources = *runtime.resources;
	bool        unplaced  = program.has_address_writes || program.info.uses_dma ||
	                resources.buffers.size() != program.info.buffers.size() ||
	                std::any_of(program.info.images.begin(), program.info.images.end(), [](const auto& image) {
		                return image.written &&
		                       image.resource_class == ShaderRecompiler::IR::ImageResourceClass::Storage;
	                });
	const auto count = std::min(program.info.buffers.size(), resources.buffers.size());
	for (size_t i = 0; i < count; i++) {
		const auto& info = program.info.buffers[i];
		if (!info.written) {
			continue;
		}
		const auto descriptor = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]);
		if (info.indirect_root != ShaderRecompiler::IR::BufferResource::NoIndirectBuffer ||
		    descriptor.SwizzleEnabled()) {
			unplaced = true;
			continue;
		}
		const uint64_t base = descriptor.Base48();
		const uint64_t size = descriptor.GetSize();
		if (base != 0 && size != 0) {
			buffer.NoteChainWrite(base, base + size);
		}
	}
	g_chain_unplaced_writes += unplaced ? 1u : 0u;
}

// KYTY_CHAIN_DEPS: what a chained dispatch reads and writes, as guest ranges of its host-evaluated
// buffer descriptors (plus `args` for an indirect dispatch). Before a dispatch after a deferred guest
// flush (CommandBuffer::DeferGuestFlush) records anything, the pending barrier is recorded if it
// accesses memory the host cannot place or overlaps the accesses before that flush.
// KYTY_DEBUG_CHAIN_DEPS_STATS=1 (with KYTY_CHAIN_DEPS): every 5 s, why dispatches could not be
// placed (by reason, and the 6 shaders behind most of them). An unplaced dispatch keeps every
// guest flush of its chain a full barrier (85% of the compute-chain flushes, fight 2026-12-05).
static void NoteChainDepsReason(const char* reason, uint64_t shader) {
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_CHAIN_DEPS_STATS") != nullptr;
	if (!enabled) [[likely]] {
		return;
	}
	static std::map<std::string, uint64_t>                       reasons;
	static std::map<std::pair<std::string, uint64_t>, uint64_t> shaders;
	static auto                                                  start = std::chrono::steady_clock::now();
	reasons[reason != nullptr ? reason : "placed"]++;
	if (reason != nullptr) {
		shaders[{reason, shader}]++;
	}
	if (std::chrono::steady_clock::now() - start < std::chrono::seconds(5)) {
		return;
	}
	std::string line = "chain-deps 5 s:";
	for (const auto& [name, n]: reasons) {
		line += fmt::format(" {}={}", name, n);
	}
	std::vector<std::pair<uint64_t, std::pair<std::string, uint64_t>>> top;
	for (const auto& [key, n]: shaders) {
		top.push_back({n, key});
	}
	std::sort(top.rbegin(), top.rend());
	for (size_t i = 0; i < top.size() && i < 6; i++) {
		line += fmt::format(" | {}:{:016x}={}", top[i].second.first, top[i].second.second, top[i].first);
	}
	std::printf("%s\n", line.c_str());
	std::fflush(stdout);
	reasons.clear();
	shaders.clear();
	start = std::chrono::steady_clock::now();
}

static void ChainDeps(const CommandBuffer& buffer, const ShaderStageRuntime& runtime,
                      const PreparedBindings& bindings, uint64_t args_addr = 0) {
	// Opening the graphics buffer later would reset what is noted here (CommandBuffer::Begin).
	buffer.GetContext().GetCommandScheduler().CloseAsyncBundle();
	static const bool configured = [] {
		const char* text = KYTY_GETENV("KYTY_CHAIN_DEPS");
		return text == nullptr || text[0] != '0';
	}();
	if (!configured) {
		return;
	}
	if (!CommandBuffer::ChainDepsEnabled()) {
		// The in-run A/B is off: a flush deferred before the switch is recorded now, and the chain
		// is not tracked (no deferral until the next one).
		if (buffer.ChainDeferred()) {
			buffer.FlushChain();
		}
		buffer.NoteChainAccesses({}, true);
		return;
	}
	const auto& program   = *runtime.program;
	const auto& resources = *runtime.resources;
	// KYTY_CHAIN_DEPS_IMAGES=1 (default on): images are placed by the guest range of the cached
	// image each binding resolved to (storage writes no longer make the chain unplaced; every read
	// counts too). Bindless images still do.
	static const bool images_placed = [] {
		const char* text = KYTY_GETENV("KYTY_CHAIN_DEPS_IMAGES");
		return text == nullptr || text[0] != '0';
	}();
	const bool storage_writes =
	    std::any_of(program.info.images.begin(), program.info.images.end(), [](const auto& image) {
		    return image.written && image.resource_class == ShaderRecompiler::IR::ImageResourceClass::Storage;
	    });
	// The first reason the dispatch cannot be placed, for KYTY_DEBUG_CHAIN_DEPS_STATS.
	// GDS is a single 64 KiB host buffer outside the 48-bit guest VA space, placed below as a
	// synthetic range so non-GDS dispatches can skip flushes while GDS-to-GDS still conflicts.
	const char* reason = program.has_address_writes                            ? "address-writes"
	                     : program.info.uses_dma                               ? "dma"
	                     : bindings.shared_memory.buffer != nullptr            ? "shared-memory"
	                     : resources.buffers.size() != program.info.buffers.size() ? "buffer-count"
	                     : storage_writes && !images_placed                    ? "storage-image"
	                     : images_placed && !bindings.bindless_images.empty()  ? "bindless"
	                                                                           : nullptr;
	thread_local std::vector<CommandBuffer::ChainRange> ranges;
	ranges.clear();
	if (bindings.gds.buffer != nullptr) {
		constexpr uint64_t kGdsSyntheticBase = 0xFFFF000000000000ULL;
		constexpr uint64_t kGdsSyntheticSize = 65536ULL;
		ranges.push_back({kGdsSyntheticBase, kGdsSyntheticBase + kGdsSyntheticSize, true});
	}
	if (args_addr != 0) {
		ranges.push_back({args_addr, args_addr + sizeof(vk::DispatchIndirectCommand), false});
	}
	const auto count = std::min(program.info.buffers.size(), resources.buffers.size());
	for (size_t i = 0; i < count && reason == nullptr; i++) {
		const auto& info = program.info.buffers[i];
		if (!info.read && !info.written) {
			continue;
		}
		const auto descriptor = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]);
		if (info.indirect_root != ShaderRecompiler::IR::BufferResource::NoIndirectBuffer) {
			reason = "indirect-buffer";
			break;
		}
		if (descriptor.SwizzleEnabled()) {
			reason = "swizzled-buffer";
			break;
		}
		const uint64_t base = descriptor.Base48();
		const uint64_t size = descriptor.GetSize();
		if (base != 0 && size != 0) {
			ranges.push_back({base, base + size, info.written});
		}
	}
	if (images_placed && reason == nullptr) {
		auto& cache = buffer.GetContext().GetTextureCache();
		for (size_t i = 0; i < program.info.images.size(); i++) {
			const auto& image = program.info.images[i];
			if (i >= bindings.image_sources.size()) {
				reason = "image-unresolved";
				break;
			}
			const auto& source = bindings.image_sources[i];
			if (source.null_image) {
				continue;
			}
			// The image the binding holds when the lookup memo is empty (storage images bound
			// directly: 5429ea1e, 0df40019 and 3a4e5bbe were ~95% of the unresolved, 2026-12-06).
			const ImageId id = source.found ? source.found
			                   : i < bindings.images.size() ? bindings.images[i].image_id
			                                                : ImageId {};
			if (!id) {
				reason = "image-unresolved";
				break;
			}
			// PeekImage: between PrepareBindings and CommitBindings an image can be replaced and freed
			// (Nsight fight 20261206_003049: GetImage on a freed id); a freed one counts as unresolved.
			const auto* cached = cache.PeekImage(id);
			if (cached == nullptr || cached->info.data.address == 0 || cached->info.data.size == 0) {
				reason = "image-unresolved";
				break;
			}
			const auto& data = cached->info.data;
			ranges.push_back({data.address, data.address + data.size,
			                  image.written && image.resource_class == ShaderRecompiler::IR::ImageResourceClass::Storage});
		}
	}
	const bool unplaced = reason != nullptr;
	NoteChainDepsReason(reason, program.shader_hash);
	if (buffer.ChainDeferred() && (unplaced || buffer.ChainDepsConflict(ranges))) {
		DrainStats::NoteBarrier(unplaced ? "compute-chain flush after deferral (unplaced)"
		                                 : "compute-chain flush after deferral (overlap)");
		buffer.FlushChain();
	}
	buffer.NoteChainAccesses(ranges, unplaced);
}

// KYTY_DEBUG_DISPATCH_BINDINGS=1: for the dispatches of the shaders at the early device losses in
// Ghost of Yotei, one line per image binding element as the dispatch records it: the image, its
// view, its tracked layout and memory, and the tick the recent-image ring saw it created.
static bool DispatchBindingsEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_DISPATCH_BINDINGS");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

static void LogDispatchBindings(RenderContext& context,
                                const ShaderRecompiler::IR::CompiledShaderInfo& program,
                                const PreparedBindings& bindings) {
	static constexpr std::array<uint64_t, 4> Watched {0xc427e96d8e8678cdull, 0x6b264377af50d025ull,
	                                                   0x79b9dff52896199dull, 0x8561056a850df874ull};
	if (std::find(Watched.begin(), Watched.end(), program.shader_hash) == Watched.end()) {
		return;
	}
	static uint64_t tick_seen  = 0;
	static uint32_t tick_index = 0;
	const auto      tick       = context.GetCommandScheduler().CurrentTick();
	tick_index                 = tick == tick_seen ? tick_index + 1u : 0u;
	tick_seen                  = tick;
	auto& cache = context.GetTextureCache();
	for (const auto& binding: program.bindings.descriptors) {
		const auto number = static_cast<uint32_t>(binding.kind);
		if (number < ShaderRecompiler::IR::FirstImageBinding ||
		    number >= ShaderRecompiler::IR::FirstImageBinding + ShaderRecompiler::IR::ImageBindingCount) {
			continue;
		}
		for (size_t element = 0; element < binding.resources.size(); ++element) {
			const auto resource = binding.resources[element];
			if (resource >= bindings.images.size()) {
				std::printf("dispatch-binding: tick=%" PRIu64 " index=%u shader=%016" PRIx64
				            " binding=%u[%zu] resource=%u not prepared\n",
				            tick, tick_index, program.shader_hash, number, element, resource);
				continue;
			}
			const auto& texture = bindings.images[resource];
			const auto* image   = cache.PeekImage(texture.image_id);
			if (image == nullptr) {
				std::printf("dispatch-binding: tick=%" PRIu64 " index=%u shader=%016" PRIx64
				            " binding=%u[%zu] image_id=%u NOT IN CACHE view=0x%" PRIx64 "\n",
				            tick, tick_index, program.shader_hash, number, element,
				            static_cast<uint32_t>(texture.image_id.index),
				            reinterpret_cast<uint64_t>(static_cast<VkImageView>(texture.image_view)));
				continue;
			}
			const auto vk_image = reinterpret_cast<uint64_t>(static_cast<VkImage>(image->backing.image));
			const char* memory  = image->backing.image == nullptr ? "no-image"
			                      : image->backing.allocation != nullptr ? "bound"
			                                                              : "not-bound";
			const auto created = RecentImageCreatedTick(vk_image);
			std::printf("dispatch-binding: tick=%" PRIu64 " index=%u shader=%016" PRIx64
			            " binding=%u[%zu] %s guest=0x%016" PRIx64 " size=0x%" PRIx64
			            " extent=%ux%ux%u layers=%u mips=%u guest_format=%u vkformat=%u image=0x%" PRIx64
			            " view=0x%" PRIx64 " bound_layout=%d tracked_layout=%d memory=%s registered=%d"
			            " created_tick=%s%" PRIu64 " last_access_tick=%" PRIu64
			            " barrier_this_tick=unknown\n",
			            tick, tick_index, program.shader_hash, number, element,
			            texture.desc.type == TextureCache::BindingType::Storage ? "storage" : "sampled",
			            image->info.data.address, image->info.data.size, image->info.extent.width,
			            image->info.extent.height, image->info.extent.depth,
			            image->info.resources.layers, image->info.resources.levels,
			            static_cast<uint32_t>(image->info.guest_format),
			            static_cast<uint32_t>(image->backing.format), vk_image,
			            reinterpret_cast<uint64_t>(static_cast<VkImageView>(texture.image_view)),
			            static_cast<int>(texture.layout), static_cast<int>(image->backing.state.layout),
			            memory, image->registered ? 1 : 0, created == 0 ? "unknown/" : "", created,
			            image->tick_accessed_last);
		}
	}
	std::fflush(stdout);
}

// KYTY_ASYNC_QUEUE=1: the dispatches that may run on the async queue (CommandScheduler::
// BeginAsyncSlice), KYTY_ASYNC_QUEUE_SHADERS: hex hash prefixes separated by commas (default the
// cloth solver 11699e14, one workgroup per dispatch); "ring" adds every dispatch of a guest
// asynchronous compute ring.
static bool AsyncQueueListed(uint64_t hash) {
	static const std::vector<std::string> list = [] {
		std::vector<std::string> prefixes;
		const char*              text = KYTY_GETENV("KYTY_ASYNC_QUEUE_SHADERS");
		for (std::string_view rest = text != nullptr ? text : "11699e14"; !rest.empty();) {
			const auto comma = rest.find(',');
			if (comma != 0) {
				prefixes.emplace_back(rest.substr(0, comma));
			}
			rest = comma == std::string_view::npos ? std::string_view {} : rest.substr(comma + 1);
		}
		return prefixes;
	}();
	const auto hex = fmt::format("{:016x}", hash);
	return std::ranges::any_of(list, [&](const std::string& prefix) {
		return prefix == "ring" ? DrainStats::t_async_compute : hex.starts_with(prefix);
	});
}

// Why a listed dispatch must stay on the graphics queue, or null. The async queue takes only a
// dispatch whose every memory access is one of its bound buffer ranges: the scheduler then knows
// each range the async queue may still be using (CommandScheduler::AsyncCheck). Images (layouts
// and caches are per queue in effect), memory by address (DMA, bindless, GPU-selected V#s, table
// mode, dirty-track bitmaps), GDS and the shared LDS spill buffer (used by every dispatch) do not
// qualify.
// KYTY_DEBUG_CLOUD32=<comma-separated modes>: proof switch for the frame-225 99c47b82 hang.
//   trace (or 1): logs mid-dispatch ring-wrap tick skews on any compute dispatch, stale/invalid
//                 buffer handles, huge indirect group counts (>65536), and the first 8 dispatches
//                 of 99c47b820c0885bc (direct vs indirect, groups, track_address, stream vs vram).
//   notrack:      zeroes track_address for 99c47b820c0885bc (marking written ranges whole on the
//                 texture cache to keep eop mismatch=0), bypassing MarkTrackedWrite BDA loads/atomics.
//   barrier:      flushes the compute chain and emits a full memory barrier before 99c47b820c0885bc.
//   keepalive:<N> (handled in BufferCache::DeleteBuffer): delays VkBuffer destruction by N extra ticks.
struct Cloud32DebugConfig {
	static constexpr uint64_t TargetShader = 0x99c47b820c0885bcull;
	bool trace   = false;
	bool notrack = false;
	bool barrier = false;
};

static const Cloud32DebugConfig& Cloud32Debug() noexcept {
	static const Cloud32DebugConfig cfg = [] {
		Cloud32DebugConfig c {};
		const char*        text = KYTY_GETENV("KYTY_DEBUG_CLOUD32");
		if (text == nullptr || text[0] == '\0' || std::strcmp(text, "0") == 0) {
			return c;
		}
		if (std::strcmp(text, "1") == 0 || std::strstr(text, "trace") != nullptr ||
		    std::strstr(text, "all") != nullptr) {
			c.trace = true;
		}
		if (std::strstr(text, "notrack") != nullptr || std::strstr(text, "all") != nullptr) {
			c.notrack = true;
		}
		if (std::strstr(text, "barrier") != nullptr || std::strstr(text, "all") != nullptr) {
			c.barrier = true;
		}
		std::printf("cloud32-debug: active (trace=%d notrack=%d barrier=%d raw='%s')\n",
		            c.trace ? 1 : 0, c.notrack ? 1 : 0, c.barrier ? 1 : 0, text);
		std::fflush(stdout);
		return c;
	}();
	return cfg;
}

static void Cloud32TraceDispatch(RenderContext& context, const char* kind,
                                 const ShaderRecompiler::IR::CompiledShaderInfo& program,
                                 const PreparedBindings& bindings, uint32_t gx, uint32_t gy,
                                 uint32_t gz, uint64_t args_addr, uint64_t prep_tick,
                                 uint64_t final_tick, uint32_t rebind_retries) {
	const auto& cfg = Cloud32Debug();
	if (!cfg.trace) [[likely]] {
		return;
	}
	const bool tick_skew  = final_tick != prep_tick || rebind_retries != 0u;
	const bool is_target  = program.shader_hash == Cloud32DebugConfig::TargetShader;
	const bool huge_group = gx > 65536u || gy > 65536u || gz > 65536u;
	uint64_t   track_addr = 0;
	if (program.bindings.track) {
		const auto dword = program.bindings.TrackDword();
		if (dword + 1u < bindings.shader_data.size()) {
			track_addr = uint64_t {bindings.shader_data[dword]} |
			             (uint64_t {bindings.shader_data[dword + 1u]} << 32u);
		}
	}
	auto&      cache         = context.GetBufferCache();
	const auto stream_handle = cache.ActiveStream().Handle();
	bool       bad_handle    = false;
	for (size_t i = 0; i < bindings.buffers.size(); i++) {
		const auto& info = bindings.buffers[i];
		if (info.buffer == nullptr || info.buffer == stream_handle) {
			continue;
		}
		if (i < bindings.buffer_sources.size() &&
		    !cache.IsBufferHandle(bindings.buffer_sources[i].id, info.buffer)) {
			bad_handle = true;
		}
	}
	if (!tick_skew && !huge_group && !bad_handle && !is_target) {
		return;
	}
	static std::atomic<uint32_t> target_samples {0};
	static std::atomic<uint32_t> anomaly_logs {0};
	const bool                   anomaly = tick_skew || huge_group || bad_handle || (is_target && track_addr != 0);
	if (anomaly) {
		if (anomaly_logs.fetch_add(1, std::memory_order_relaxed) >= 64u) {
			return;
		}
	} else {
		if (target_samples.fetch_add(1, std::memory_order_relaxed) >= 8u) {
			return;
		}
	}
	std::printf("cloud32: %s cs=%016" PRIx64 " groups=%ux%ux%u args=0x%016" PRIx64
	            " prep_tick=%" PRIu64 " tick=%" PRIu64 " retries=%u track=0x%016" PRIx64
	            " bad_handle=%d%s\n",
	            kind, program.shader_hash, gx, gy, gz, args_addr, prep_tick, final_tick,
	            rebind_retries, track_addr, bad_handle ? 1 : 0,
	            anomaly ? " [ANOMALY]" : "");
	for (size_t i = 0; i < bindings.buffers.size(); i++) {
		const auto& info = bindings.buffers[i];
		const auto  src  = i < bindings.buffer_sources.size()
		                       ? bindings.buffer_sources[i]
		                       : PreparedBindings::BufferSource {};
		const char* where = info.buffer == nullptr       ? "null"
		                    : info.buffer == stream_handle ? "stream-host"
		                    : cache.IsBufferHandle(src.id, info.buffer)
		                        ? (cache.GetBuffer(src.id).IsDeviceLocal() ? "vram" : "host-buf")
		                        : "STALE-HANDLE";
		const bool written = i < program.info.buffers.size() && program.info.buffers[i].written;
		std::printf("cloud32:   b%zu %s %s handle=0x%016" PRIx64 " off=0x%" PRIx64 " range=0x%" PRIx64
		            " guest=0x%016" PRIx64 "+0x%" PRIx64 "\n",
		            i, written ? "RW" : "RO", where,
		            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(static_cast<VkBuffer>(info.buffer))),
		            static_cast<uint64_t>(info.offset), static_cast<uint64_t>(info.range),
		            src.address, src.size);
	}
	std::fflush(stdout);
}

static void Cloud32MaybeDisableTrack(RenderContext& context,
                                     const ShaderRecompiler::IR::CompiledShaderInfo& program,
                                     PreparedBindings& bindings) {
	if (!Cloud32Debug().notrack || program.shader_hash != Cloud32DebugConfig::TargetShader ||
	    !program.bindings.track) [[likely]] {
		return;
	}
	const auto dword = program.bindings.TrackDword();
	if (dword + 1u < bindings.shader_data.size() &&
	    (bindings.shader_data[dword] | bindings.shader_data[dword + 1u]) != 0u) {
		bindings.shader_data[dword]      = 0u;
		bindings.shader_data[dword + 1u] = 0u;
		// Preserve eop mismatch=0: mark any written buffer range whole on the texture cache.
		for (size_t i = 0; i < program.info.buffers.size() && i < bindings.buffer_sources.size(); i++) {
			if (program.info.buffers[i].written && bindings.buffer_sources[i].size != 0) {
				context.GetTextureCache().OnBufferGpuWrite(bindings.buffer_sources[i].address,
				                                           bindings.buffer_sources[i].size);
			}
		}
	}
}

// KYTY_HAIR_QUEUE: the hair tile binning, and what its ring runs next on the same buffers (on the
// graphics queue that would make all drawing wait for the hair).
static bool HairQueueTakes(const CommandScheduler& scheduler, const ShaderStageRuntime& stage,
                           const PreparedBindings& bindings, const vk::DescriptorBufferInfo& args) {
	if (!DrainStats::t_async_compute) {
		return false;
	}
	if (stage.program->shader_hash == 0xeaa2e4314416a692ull) {
		return true;
	}
	const auto& buffers = stage.program->info.buffers;
	for (size_t i = 0; i < std::min(buffers.size(), bindings.buffers.size()); i++) {
		const auto& info = bindings.buffers[i];
		if (scheduler.AsyncOverlaps(info.buffer, info.offset, info.range, buffers[i].written)) {
			return true;
		}
	}
	return scheduler.AsyncOverlaps(args.buffer, args.offset, args.range, false);
}

// KYTY_HAIR_QUEUE: the images of a dispatch for the async queue get their layout in the graphics
// buffer, as CommitBindings would give it. False: one is not a plain sampled image both queue
// families share, so the dispatch stays.
static bool PrepareAsyncImages(RenderContext& context, CommandBuffer& buffer,
                               const PreparedBindings& bindings) {
	auto&      cache = context.GetTextureCache();
	const auto fits  = [&](const TextureBinding& binding) {
		const auto* image = cache.PeekImage(binding.image_id);
		return image != nullptr && binding.desc.type != TextureCache::BindingType::Storage &&
		       !image->info.data.Empty() && !image->info.IsDepth() && !image->binding.is_target &&
		       !image->binding.force_general && !image->binding.shader_write &&
		       image->backing.subresource_states.empty() &&
		       (context.GetGraphics().SharesImage(image->backing.format) ||
		        (HairQueueMode() == HairQueue::Dry && image->backing.format == vk::Format::eR32Sfloat));
	};
	if (!bindings.bindless_images.empty() || !std::ranges::all_of(bindings.images, fits)) {
		return false;
	}
	for (const auto& binding: bindings.images) {
		auto&      image  = cache.GetImage(binding.image_id);
		const auto layout = SampledImageLayout(image);
		if (image.NeedsTransit(layout, vk::AccessFlagBits2::eShaderRead, {})) {
			image.Transit(layout, vk::AccessFlagBits2::eShaderRead, {}, buffer.Handle());
			if (image.NeedsTransit(layout, vk::AccessFlagBits2::eShaderRead, {})) {
				return false;
			}
		}
	}
	return true;
}

static const char* AsyncQueueRefusal(const ShaderStageRuntime& stage, const PreparedBindings& bindings,
                                     const PipelineCache::Pipeline& pipeline) {
	const auto& program   = *stage.program;
	const auto& resources = *stage.resources;
	if (!program.info.images.empty() && HairQueueMode() == HairQueue::Off) {
		return "images";
	}
	if (program.info.uses_dma || program.has_address_writes || pipeline.uses_bindless ||
	    program.bindings.table) {
		return "by-address";
	}
	if (resources.buffers.size() != program.info.buffers.size() ||
	    bindings.buffers.size() != program.info.buffers.size() ||
	    std::ranges::any_of(program.info.buffers, [](const auto& info) {
		    return info.indirect_root != ShaderRecompiler::IR::BufferResource::NoIndirectBuffer;
	    })) {
		return "unplaced";
	}
	if (bindings.gds.buffer || bindings.shared_memory.buffer) {
		return "gds-or-lds";
	}
	// KYTY_GPU_DIRTY_TRACK: a nonzero entry address means the stores mark image bitmaps.
	// KYTY_HAIR_QUEUE names the bitmaps' bytes as written instead (AsyncSlice).
	if (program.bindings.track && HairQueueMode() == HairQueue::Off) {
		const auto dword = program.bindings.TrackDword();
		if (dword + 1 >= bindings.shader_data.size() ||
		    (bindings.shader_data[dword] | bindings.shader_data[dword + 1]) != 0) {
			return "dirty-track";
		}
	}
	if (DebugFullBarriers()) {
		return "full-barriers";
	}
	return nullptr;
}

// KYTY_ASYNC_QUEUE and KYTY_HAIR_QUEUE: everything the preparation recorded (uploads, copies) stays in
// the graphics buffer, which the async buffer waits for; the async buffer gets only the bindings and
// the dispatch. The slice ends with this object.
struct AsyncSlice {
	CommandScheduler* scheduler = nullptr;

	AsyncSlice() = default;
	KYTY_CLASS_NO_COPY(AsyncSlice);
	~AsyncSlice() {
		if (scheduler != nullptr) {
			scheduler->EndAsyncSlice();
		}
	}

	// `track`: the entries RebindBuffers made (KYTY_GPU_DIRTY_TRACK); `args`: an indirect dispatch's
	// group counts.
	void Begin(RenderContext& context, CommandBuffer& buffer, const ShaderStageRuntime& stage,
	           const PreparedBindings& bindings, const PipelineCache::Pipeline& pipeline,
	           std::span<const uint32_t> track, const vk::DescriptorBufferInfo& args = {}) {
		auto&       target  = context.GetCommandScheduler();
		const auto& program = *stage.program;
		const bool  hair    = HairQueueMode() != HairQueue::Off;
		if (!target.AsyncQueueEnabled() || !(hair ? HairQueueTakes(target, stage, bindings, args)
		                                          : AsyncQueueListed(program.shader_hash))) [[likely]] {
			return;
		}
		const char* refusal = AsyncQueueRefusal(stage, bindings, pipeline);
		if (refusal == nullptr && !PrepareAsyncImages(context, buffer, bindings)) {
			refusal = "image-state";
		}
		if (refusal != nullptr) {
			target.NoteAsyncRefusal(refusal, program.shader_hash);
			return;
		}
		// What earlier dispatches left pending belongs to the graphics buffer.
		// (Directly after another slice there is nothing pending: the same async buffer goes on.)
		if (!target.AsyncHeld() || !g_deferred_tc_batch.items.empty()) {
			(void)buffer.Handle();
		}
		target.BeginAsyncSlice();
		scheduler = &target;
		for (size_t i = 0; i < bindings.buffers.size(); i++) {
			const auto& info = bindings.buffers[i];
			target.AsyncBindBuffer(info.buffer, info.offset, info.range, program.info.buffers[i].written);
		}
		target.AsyncBindBuffer(args.buffer, args.offset, args.range, false);
		for (size_t i = 0; i + 3 < track.size(); i += ShaderRecompiler::IR::TrackEntryDwords) {
			if (const auto bitmap = track[i] | (uint64_t {track[i + 1]} << 32u); bitmap != 0) {
				const auto info = context.GetTextureCache().TrackRange(bitmap, track[i + 3]);
				target.AsyncBindBuffer(info.buffer, info.offset, info.range, true);
			}
		}
		for (const auto& binding: bindings.images) {
			target.AsyncBindImage(context.GetTextureCache().GetImage(binding.image_id).backing.image);
		}
	}
};

// Whether something is to be done in front of a compute step's own commands: KYTY_DEBUG_CLOUD32's barrier, and the thread's place for
// KYTY_GT_WHERE. (One test for both.)
static bool StepWatched() noexcept {
	static const bool watched = Cloud32Debug().barrier || GtWhere::On();
	return watched;
}

bool RenderExecutor::DispatchDirect(uint64_t submit_id, CommandBuffer& buffer,
                                    uint32_t thread_group_x, uint32_t thread_group_y,
                                    uint32_t thread_group_z, uint32_t mode, bool may_defer,
                                    bool may_defer_reads) {
	EXIT_IF(buffer.IsInvalid());
	m_context.GetCommandScheduler().PopPendingOperations(false);
	m_context.GetBufferCache().StampGpuWrites();
	m_context.GetTextureCache().BeginBindings();
	auto& ctx    = buffer.GetRegisters();
	auto& sh_ctx = buffer.GetShaders();

	buffer.SetDebugInfo(static_cast<uint32_t>(CommandBufferDebugOp::DispatchDirect), submit_id,
	                    thread_group_x, thread_group_y, thread_group_z, mode,
	                    sh_ctx.GetCs().cs_regs.data_addr);
	s_debug_groups[0] = thread_group_x;
	s_debug_groups[1] = thread_group_y;
	s_debug_groups[2] = thread_group_z;
	s_debug_args      = 0;

	if (thread_group_x == 0 || thread_group_y == 0 || thread_group_z == 0) {
		static std::atomic<uint32_t> log_count {0};
		if (log_count.fetch_add(1, std::memory_order_relaxed) < 32) {
			LOGF("GraphicsRenderDispatchDirect: skipping zero-sized dispatch groups=%ux%ux%u "
			     "mode=0x%08" PRIx32 " shader=0x%016" PRIx64 "\n",
			     thread_group_x, thread_group_y, thread_group_z, mode,
			     sh_ctx.GetCs().cs_regs.data_addr);
		}
		return true;
	}

	Common::LockGuard lock(m_context.GetMutex());
	GtWhere::Mark(GtWhere::LookUp); // KYTY_GT_WHERE. (Up to here: Start, see ProcessPm4.)
	if (sh_ctx.GetCs().cs_regs.data_addr == 0) {
		LOGF("GraphicsRenderDispatchDirect: temporary: ignoring dispatch with null CS shader, "
		     "groups=%ux%ux%u mode=%u\n",
		     thread_group_x, thread_group_y, thread_group_z, mode);
		return true;
	}

	if (sh_ctx.GetCs().cs_regs.data_addr == 0) {
		return true;
	}

	constexpr uint32_t DISPATCH_INITIATOR_USE_THREAD_DIMENSIONS = 1u << 5u;
	constexpr uint32_t DISPATCH_INITIATOR_BASE_BITS             = 0x41u;
	constexpr uint32_t DISPATCH_INITIATOR_MODIFIER_BITS         = 0xa038u;
	constexpr uint32_t DISPATCH_INITIATOR_KNOWN_MASK =
	    DISPATCH_INITIATOR_BASE_BITS | DISPATCH_INITIATOR_MODIFIER_BITS;

	const uint32_t unknown_mode_bits = mode & ~DISPATCH_INITIATOR_KNOWN_MASK;
	if (unknown_mode_bits != 0) {
		static std::atomic<uint32_t> log_count {0};
		if (log_count.fetch_add(1, std::memory_order_relaxed) < 32) {
			LOGF("GraphicsRenderDispatchDirect: unknown dispatch initiator bits "
			     "mode=0x%08" PRIx32 " unknown=0x%08" PRIx32 " shader=0x%016" PRIx64
			     " groups=%ux%ux%u\n",
			     mode, unknown_mode_bits, sh_ctx.GetCs().cs_regs.data_addr, thread_group_x,
			     thread_group_y, thread_group_z);
		}
	}

	const auto& cs_regs = sh_ctx.GetCs();
	const auto& sh_regs = ctx.GetShaderRegisters();

	ShaderComputeInputInfo input_info {};
	const bool use_thread_dimensions = (mode & DISPATCH_INITIATOR_USE_THREAD_DIMENSIONS) != 0;
	input_info.dispatch_thread_dimensions = use_thread_dimensions;
	input_info.workgroup_counts[0] = thread_group_x;
	input_info.workgroup_counts[1] = thread_group_y;
	input_info.workgroup_counts[2] = thread_group_z;
	if (use_thread_dimensions) {
		const uint32_t group_sizes[] = {cs_regs.cs_regs.num_thread_x, cs_regs.cs_regs.num_thread_y,
		                                cs_regs.cs_regs.num_thread_z};
		for (uint32_t axis = 0; axis < 3u; ++axis) {
			const auto size = std::max(group_sizes[axis], 1u);
			const auto threads = input_info.workgroup_counts[axis];
			input_info.workgroup_counts[axis] = threads / size + (threads % size != 0u);
		}
	}
	// KYTY_DEFER_DIRTY_READS: the program lookup reads the shader's tables; bytes a dispatch wrote
	// on the GPU are waited for here by deferring, not by draining in the read's fault.
	if (may_defer_reads && m_context.GetBufferCache().DeferDirtyReads(cs_regs.cs_regs.data_addr) != 0) {
		return false;
	}
	const BufferCache::ReadSiteScope read_site(may_defer_reads ? cs_regs.cs_regs.data_addr : 0);
	const auto compute_program = [&] {
		DrainStats::SlowLookupTimer compile_timer(DrainStats::Kind::ShaderCompile);
		return m_context.GetPipelineCache().GetComputeProgram(cs_regs, sh_regs, input_info,
		                                                      ProgramWait::Wait, nullptr, &mode);
	}();
	g_draw_phases.BeginStep();
	if (!compute_program) {
		// Temporary until RT is implemented.
		return true;
	}
	// Nothing is recorded or bound before this point, so the packet can run again later.
	if (may_defer && !m_context.GetPipelineCache().ComputePipelineReady(input_info, compute_program)) {
		return false;
	}
	if (DebugSkipShader(input_info.stage.program->shader_hash, DebugShaderKind::Compute))
	    [[unlikely]] {
		return true;
	}
	if (use_thread_dimensions) {
		input_info.dispatch_threads_num[0]    = thread_group_x;
		input_info.dispatch_threads_num[1]    = thread_group_y;
		input_info.dispatch_threads_num[2]    = thread_group_z;
	}

	const auto& program   = *input_info.stage.program;
	const auto& resources = *input_info.stage.resources;
	NoteDispatchRepeat(program.shader_hash, resources);
	{
		const std::array groups {thread_group_x, thread_group_y, thread_group_z};
		DebugCheckBvh(program, resources, groups.data());
		if (StampTraceEnabled()) [[unlikely]] {
			StampTraceDispatch(program.shader_hash);
		}
	}
	// Ghost of Yotei clears each shadow map's HTile with a dispatch that reads and rewrites every
	// HTile word in place (no address swizzle, one buffer exactly on the metadata). It is not a
	// proven full overwrite, so it is not consumed, but the clear is recorded for the next draw:
	// without it the depth target was never cleared and every caster failed the depth test.
	// KYTY_COMPUTE_FAST_PATH=1 (cloud-29b): a dispatch none of whose written buffers can be metadata
	// (TextureCache::MayBeMeta) skips the metadata checks below: each would find nothing.
	// KYTY_VERIFY_COMPUTE_FAST_PATH=1 asks IsMeta as well and ends the session on a miss.
	static const bool compute_fast = [] {
		const char* text = KYTY_GETENV("KYTY_COMPUTE_FAST_PATH");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	static const bool verify_compute_fast = KYTY_GETENV("KYTY_VERIFY_COMPUTE_FAST_PATH") != nullptr;
	bool              may_write_meta      = true;
	if (compute_fast) {
		auto&      tex_cache = m_context.GetTextureCache();
		const auto count     = std::min(program.info.buffers.size(), resources.buffers.size());
		may_write_meta       = false;
		for (size_t i = 0; i < count && !may_write_meta; i++) {
			if (!program.info.buffers[i].written) {
				continue;
			}
			const auto base = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]).Base48();
			may_write_meta  = tex_cache.MayBeMeta(base);
			if (!may_write_meta && verify_compute_fast && tex_cache.IsMeta(base)) [[unlikely]] {
				EXIT("compute-fast-path verify: MayBeMeta missed 0x%016" PRIx64 "\n", base);
			}
		}
	}
	if (may_write_meta) {
		RecordHtileRewriteClear(input_info);
	}
	// A fill consumed as a metadata clear may also cover color images over exactly its memory:
	// Ghost of Yotei's 8-bit shadow mask lives at an address a depth target used once as its HTile
	// base, so every later "Clear G-Buffer" fill of the mask became an HTile clear only and the
	// mask kept stale contents. The fill writes the same bytes under both, so both get the clear.
	// KYTY_META_DISPATCH_RUN=1 (upstream 01ce9738): a metadata write is recorded as a clear but the
	// dispatch still runs, since cached metadata addresses can be reused as ordinary buffers. Off by
	// default: with it ASTRO BOT's bot gallery showed empty grey tiles (2026-10-14).
	static const bool meta_dispatch_run = KYTY_GETENV("KYTY_META_DISPATCH_RUN") != nullptr;
	// KYTY_META_CLEAR_FILL_ONLY=1 (the title black tiles at resolution steps): a dispatch is replaced by a
	// metadata clear only when it is a proven uniform fill (ResolveComputeBufferFill). Any other
	// dispatch writing an address the cache holds as metadata (a retired depth target's HTile the game
	// now uses for its own data, e.g. a tile list) runs. KYTY_DEBUG_HTILE_SYNTH=1 names those.
	static const bool meta_fill_only = [] {
		const char* text = KYTY_GETENV("KYTY_META_CLEAR_FILL_ONLY");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	const auto meta_clear_allowed = [&] {
		if (!meta_fill_only) {
			return true;
		}
		ShaderBufferResource fill_descriptor {};
		uint32_t             fill_value = 0;
		uint64_t             fill_size  = 0;
		if (ResolveComputeBufferFill(input_info, thread_group_x, thread_group_y, thread_group_z, mode,
		                             fill_descriptor, fill_value, fill_size)) {
			return true;
		}
		static const bool log = KYTY_GETENV("KYTY_DEBUG_HTILE_SYNTH") != nullptr;
		if (log) [[unlikely]] {
			auto&      cache = m_context.GetTextureCache();
			const auto count = std::min(program.info.buffers.size(), resources.buffers.size());
			for (size_t i = 0; i < count; i++) {
				const auto d = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]);
				if (program.info.buffers[i].written && cache.IsMeta(d.Base48())) {
					static std::atomic<uint32_t> logs {0};
					if (logs.fetch_add(1, std::memory_order_relaxed) < 2000) {
						std::printf("meta-clear-refused: cs %016" PRIx64 " buffer %zu base=0x%" PRIx64
						            " size=0x%" PRIx64 " read=%d groups=%ux%ux%u\n",
						            program.shader_hash, i, d.Base48(), static_cast<uint64_t>(d.GetSize()),
						            program.info.buffers[i].read ? 1 : 0, thread_group_x, thread_group_y,
						            thread_group_z);
						std::fflush(stdout);
					}
				}
			}
		}
		return false;
	};
	const auto consume_fill = [&] {
		if (!may_write_meta) {
			return TryConsumeComputeImageClear(input_info, buffer, thread_group_x, thread_group_y,
			                                   thread_group_z, mode);
		}
		if (meta_dispatch_run) {
			(void)TryConsumeComputeMetaClear(input_info, buffer, thread_group_x, thread_group_y,
			                                 thread_group_z, mode, false);
		} else if (meta_clear_allowed() &&
		           TryConsumeComputeMetaClear(input_info, buffer, thread_group_x, thread_group_y,
		                                      thread_group_z, mode)) {
			(void)TryConsumeComputeImageClear(input_info, buffer, thread_group_x, thread_group_y,
			                                  thread_group_z, mode);
			return true;
		}
		return TryConsumeComputeImageClear(input_info, buffer, thread_group_x, thread_group_y,
		                                   thread_group_z, mode);
	};
	// KYTY_DEBUG_META_FILL=1: while KYTY_DEBUG_FRAME_PASSES records, every dispatch that writes a
	// buffer and uses no image prints each buffer, whether the cache knows it as metadata, and
	// whether the dispatch was consumed as a clear (an HTile fast clear the cache does not
	// recognize runs as a plain fill) or remembered as a late HTile clear.
	static const bool meta_fill_log = KYTY_GETENV("KYTY_DEBUG_META_FILL") != nullptr;
	const bool        meta_fill_note = meta_fill_log && FramePassesRecording() &&
	                            program.info.images.empty() &&
	                            std::ranges::any_of(program.info.buffers,
	                                                [](const auto& b) { return b.written; });
	// Metadata state before consumption: a consumed clear does not change it, but the log
	// should show what the decision saw.
	std::string meta_fill_text;
	if (meta_fill_note) [[unlikely]] {
		auto&      cache = m_context.GetTextureCache();
		const auto count = std::min(program.info.buffers.size(), resources.buffers.size());
		for (size_t i = 0; i < count; i++) {
			const auto d = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]);
			meta_fill_text += fmt::format(" b{}{}{} 0x{:x}+0x{:x} meta={}", i,
			                              program.info.buffers[i].read ? "r" : "",
			                              program.info.buffers[i].written ? "w" : "", d.Base48(),
			                              d.GetSize(), cache.IsMeta(d.Base48()) ? 1 : 0);
		}
	}
	const bool consumed = resources.specialization_reads.empty() && consume_fill();
	// KYTY_HTILE_LATE_CLEAR=1 (see TextureCache::NotePendingHtileFill): a proven uniform fill
	// that leaves every HTile word cleared (ZMASK 0), at an address not known as HTile, is
	// remembered; it still runs as the buffer write it is. An HTile base is 32 KiB aligned
	// (depthRenderTarget.cpp rejects anything else). Every other write of a dispatch that was
	// not consumed drops the pending fills it overlaps (the HTile no longer says "cleared").
	static const bool late_clear     = KYTY_GETENV("KYTY_HTILE_LATE_CLEAR") != nullptr;
	static const bool force_pending  = KYTY_GETENV("KYTY_DEBUG_HTILE_FORCE_PENDING") != nullptr;
	int               fill_state     = -1; // -1 not checked, 0 no uniform fill, 1 fill, 2 pending
	uint32_t          fill_value     = 0;
	if (!consumed && (late_clear || meta_fill_note)) {
		auto& cache = m_context.GetTextureCache();
		if (resources.specialization_reads.empty()) {
			ShaderBufferResource fill_descriptor {};
			uint64_t             fill_size = 0;
			fill_state = ResolveComputeBufferFill(input_info, thread_group_x, thread_group_y,
			                                      thread_group_z, mode, fill_descriptor,
			                                      fill_value, fill_size)
			                 ? 1
			                 : 0;
			const auto base = fill_descriptor.Base48();
			if (late_clear && fill_state == 1 && (fill_value & 0xfu) == 0 &&
			    (base & 0x7fffu) == 0 &&
			    (!cache.IsMeta(base) || (force_pending && cache.IsHtileMeta(base)))) {
				cache.NotePendingHtileFill(base, fill_size, fill_value);
				fill_state = 2;
			}
		}
		if (late_clear && fill_state != 2 && cache.HasPendingHtileFills()) {
			const auto count = std::min(program.info.buffers.size(), resources.buffers.size());
			for (size_t i = 0; i < count; i++) {
				if (program.info.buffers[i].written) {
					const auto d = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]);
					cache.DropPendingHtileFills(d.Base48(), std::max<uint64_t>(d.GetSize(), 1));
				}
			}
		}
	}
	if (meta_fill_note) [[unlikely]] {
		std::printf("frame-pass meta-fill cs=%016" PRIx64 " groups=%ux%ux%u spec=%zu xor=%d "
		            "consumed=%d fill=%d value=%08x%s\n",
		            program.shader_hash, thread_group_x, thread_group_y, thread_group_z,
		            resources.specialization_reads.size(), program.info.has_bitwise_xor ? 1 : 0,
		            consumed ? 1 : 0, fill_state, fill_value, meta_fill_text.c_str());
		std::fflush(stdout);
	}
	if (consumed) {
		ResetBindings();
		return true;
	}

	if (Config::GraphicsDebugDumpEnabled()) {
		const auto sampled_images = std::count_if(
		    program.info.images.begin(), program.info.images.end(), [](const auto& image) {
			    return image.resource_class == ShaderRecompiler::IR::ImageResourceClass::Sampled;
		    });
		const uint32_t frame_num = static_cast<uint32_t>(m_context.GetGpu().GetFrameNum());
		LOGF("GraphicsRenderDispatchDirect: frame=%u shader=0x%016" PRIx64
		     " hash=0x%016" PRIx64 " tick=%" PRIu64
		     " groups=%ux%ux%u mode=0x%08" PRIx32 " local=%ux%ux%u "
		     "buffers=%zu textures=%zu sampled=%zu storage=%zu samplers=%zu push=%u\n",
		     frame_num, sh_ctx.GetCs().cs_regs.data_addr, program.shader_hash,
		     m_context.GetCommandScheduler().CurrentTick(),
		     thread_group_x, thread_group_y, thread_group_z, mode,
		     input_info.threads_num[0], input_info.threads_num[1],
		     input_info.threads_num[2], program.info.buffers.size(), program.info.images.size(),
		     sampled_images, program.info.images.size() - sampled_images,
		     program.info.samplers.size(),
		     program.bindings.UsesPushData()
		         ? static_cast<uint32_t>(sizeof(ShaderRecompiler::IR::PushData))
		         : 0u);
		for (uint32_t i = 0; i < program.info.buffers.size(); i++) {
			const auto& buffer = program.info.buffers[i];
			const auto  r      = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]);
			LOGF("  CS buffer[%u]: source=%u usage=%s addr=0x%012" PRIx64
			     " stride=%u records=%u format=%u\n",
			     i, buffer.source, buffer.written ? "read-write" : "read-only", r.Base48(),
			     r.Stride(), r.NumRecords(), r.RawFormat());
		}
		for (uint32_t i = 0; i < program.info.images.size(); i++) {
			const auto& image = program.info.images[i];
			const auto  r     = DecodeNativeDescriptor<ShaderTextureResource>(resources.images[i]);
			LOGF("  CS texture[%u]: source=%u usage=%s sampled=%s addr=0x%010" PRIx64
			     " type=%u fmt=%u extent=%ux%u depth=%u levels=%u tile=%u\n",
			     i, image.source, image.written ? "read-write" : "read-only",
			     image.resource_class == ShaderRecompiler::IR::ImageResourceClass::Sampled
			         ? "true"
			         : "false",
			     r.Base40(), static_cast<uint32_t>(r.Type()), static_cast<uint32_t>(r.Format()),
			     static_cast<uint32_t>(r.Width5()) + 1u, static_cast<uint32_t>(r.Height5()) + 1u,
			     static_cast<uint32_t>(r.Depth()) + 1u,
			     r.Type() == Prospero::ImageType::kColor2DMsaa ||
			             r.Type() == Prospero::ImageType::kColor2DMsaaArray
			         ? 1u
			         : static_cast<uint32_t>(image.r128 ? r.LastLevel() : r.MaxMip()) + 1u,
			     static_cast<uint32_t>(r.TileMode()));
		}
		for (uint32_t i = 0; i < program.info.samplers.size(); i++) {
			const auto r = DecodeNativeDescriptor<ShaderSamplerResource>(
			    resources.samplers[program.info.samplers[i].snapshot_index]);
			LOGF("  CS sampler[%u]: source=%u clamp=%u/%u/%u filter=%u/%u/%u mip=%u "
			     "lod=%u-%u bias=%d\n",
			     i, program.info.samplers[i].source, static_cast<uint32_t>(r.ClampX()),
			     static_cast<uint32_t>(r.ClampY()), static_cast<uint32_t>(r.ClampZ()),
			     static_cast<uint32_t>(r.XyMagFilter()), static_cast<uint32_t>(r.XyMinFilter()),
			     static_cast<uint32_t>(r.ZFilter()), static_cast<uint32_t>(r.MipFilter()),
			     static_cast<uint32_t>(r.MinLod()), static_cast<uint32_t>(r.MaxLod()),
			     static_cast<int32_t>(r.LodBias()));
		}
	}

	if (use_thread_dimensions) {
		auto groups_from_threads = [](uint32_t threads, uint32_t group_size) {
			return (threads == 0
			            ? 0u
			            : (threads + std::max(group_size, 1u) - 1u) / std::max(group_size, 1u));
		};

		const uint32_t old_x = thread_group_x;
		const uint32_t old_y = thread_group_y;
		const uint32_t old_z = thread_group_z;
		thread_group_x       = groups_from_threads(thread_group_x, cs_regs.cs_regs.num_thread_x);
		thread_group_y       = groups_from_threads(thread_group_y, cs_regs.cs_regs.num_thread_y);
		thread_group_z       = groups_from_threads(thread_group_z, cs_regs.cs_regs.num_thread_z);

		static std::atomic<uint32_t> log_count {0};
		if (log_count.fetch_add(1, std::memory_order_relaxed) < 32) {
			LOGF("GraphicsRenderDispatchDirect: use-thread-dimensions %ux%ux%u / %ux%ux%u -> "
			     "groups %ux%ux%u\n",
			     old_x, old_y, old_z, std::max(cs_regs.cs_regs.num_thread_x, 1u),
			     std::max(cs_regs.cs_regs.num_thread_y, 1u),
			     std::max(cs_regs.cs_regs.num_thread_z, 1u), thread_group_x, thread_group_y,
			     thread_group_z);
		}
	}

	PassCensus::NoteEnd(PassCensus::EndReason::Dispatch);
	NoteDispatchPassBreak(buffer.IsRendering());
	buffer.EndRendering();
	SyncHtileReads(input_info);
	auto& pipeline = [&]() -> PipelineCache::Pipeline& {
		DrainStats::SlowLookupTimer create_timer(DrainStats::Kind::PipelineCreate);
		return m_context.GetPipelineCache().GetComputePipeline(input_info, compute_program);
	}();
	LastWork::FirstUse(pipeline.used, LastWork::Dispatch, input_info.stage.program->shader_hash);
	static const bool compute_stage_records = [] {
		const char* text = KYTY_GETENV("KYTY_COMPUTE_STAGE_RECORDS");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	auto& bindings =
	    compute_stage_records ? StageRecord(2, input_info.stage, m_compute_bindings) : m_compute_bindings;
	DrainStats::t_binding_shader = input_info.stage.program->shader_hash;
	PrepareBindings(input_info.stage, bindings);
	if (program.bindings.dispatch_thread_dword != ShaderRecompiler::IR::PushData::NoStart) {
		std::copy(std::begin(input_info.dispatch_threads_num), std::end(input_info.dispatch_threads_num),
		          bindings.shader_data.begin() + program.bindings.dispatch_thread_dword);
	}
	FindBuffers(bindings);
	// KYTY_DEBUG_FILL_PROBE=<cs hash>: the fill analysis and dispatch shape of that shader (first 6).
	static const uint64_t fill_probe = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_FILL_PROBE");
		return text != nullptr ? std::strtoull(text, nullptr, 16) : 0ull;
	}();
	if (fill_probe != 0 && program.shader_hash == fill_probe && !resources.buffers.empty() &&
	    DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[0]).GetSize() <= 0x1000) [[unlikely]] {
		static uint32_t probes = 0;
		if (probes++ < 6) {
			const auto& f = resources.uniform_fill;
			std::printf("fill-probe: cs=%016" PRIx64 " groups=%ux%ux%u mode=0x%x threads=%ux%ux%u dims=%d "
			            "dthreads=%ux%ux%u fill kind=%d uniform=%d words=%u stride0=%u res=%u written=0x%" PRIx64 "\n",
			            program.shader_hash, thread_group_x, thread_group_y, thread_group_z, mode,
			            input_info.threads_num[0], input_info.threads_num[1], input_info.threads_num[2],
			            input_info.dispatch_thread_dimensions ? 1 : 0, input_info.dispatch_threads_num[0],
			            input_info.dispatch_threads_num[1], input_info.dispatch_threads_num[2],
			            static_cast<int>(f.kind), f.uniform ? 1 : 0, f.words, f.group_stride[0], f.resource,
			            PartialFillWriteSize(input_info, thread_group_x, thread_group_y, thread_group_z, mode));
			for (size_t i = 0; i < resources.buffers.size(); i++) {
				const auto d = DecodeNativeDescriptor<ShaderBufferResource>(resources.buffers[i]);
				std::printf("fill-probe:   b%zu 0x%016" PRIx64 " stride=%u records=%u fmt=%u swz=%d istride=%u tid=%d size=0x%" PRIx64 "\n",
				            i, d.Base48(), static_cast<uint32_t>(d.Stride()), d.NumRecords(),
				            static_cast<uint32_t>(d.Format()), d.SwizzleEnabled() ? 1 : 0,
				            static_cast<uint32_t>(d.IndexStride()), d.AddTid() ? 1 : 0, d.GetSize());
			}
			std::fflush(stdout);
		}
	}
	if (const auto written = PartialFillWriteSize(input_info, thread_group_x, thread_group_y,
	                                              thread_group_z, mode);
	    written != 0) {
		auto& source = bindings.buffer_sources[resources.uniform_fill.resource];
		if (source.size > written) {
			static std::atomic<uint32_t> logs {0};
			if (logs.fetch_add(1, std::memory_order_relaxed) < 8) {
				std::printf("fill-write-exact: cs=%016" PRIx64 " groups=%ux%ux%u mode=0x%x 0x%016" PRIx64
				            " bound 0x%" PRIx64 " -> written 0x%" PRIx64 "\n",
				            program.shader_hash, thread_group_x, thread_group_y, thread_group_z, mode,
				            source.address, source.size, written);
				std::fflush(stdout);
			}
			source.size = written;
			// Not kept: the next dispatch with this V# may launch more threads.
			source.map_generation = 0;
			source.found_kept     = false;
		}
	}
	DebugDumpDispatchInputs(m_context, input_info.stage);
	DebugWatchBaseChanges(m_context, input_info.stage);
	if (program.info.uses_dma) {
		PrefetchBvhs(m_context.GetBufferCache(), *input_info.stage.resources);
		m_context.PrepareBda();
		NoteBdaShader(program.shader_hash);
	}
	if (program.shader_hash == 0x380bb9d636390baeull && BvhCheckEnabled()) [[unlikely]] {
		static uint32_t described = 0;
		const auto&     user      = resources.user_data;
		std::array<uint32_t, 12> table {};
		if (described++ % 25u == 0u && user.size() >= 2u &&
		    LibKernel::Memory::TryReadBacking(user[0] | (uint64_t {user[1]} << 32u), table.data(),
		                                      sizeof(table))) {
			m_context.GetBufferCache().DebugDescribePage((table[10] | (uint64_t {table[11]} << 32u)) +
			                                             0x100u);
		}
	}
	// KYTY_DEBUG_READBACK_SCAN=<cs hash>:<buffer index>: before each of that shader's dispatches
	// (first 60 per range) the buffer binding is read back from the GPU and its NaN/Inf and
	// |x| > 100 floats are counted: which frame after a structure's creation first holds garbage
	// (the title cloth particle state). Waits for the GPU each time: diagnostics only.
	static const auto readback_scan = [] {
		std::pair<uint64_t, uint32_t> spec {0, 0};
		if (const char* text = KYTY_GETENV("KYTY_DEBUG_READBACK_SCAN"); text != nullptr) {
			char* end   = nullptr;
			spec.first  = std::strtoull(text, &end, 16);
			spec.second = *end == ':' ? static_cast<uint32_t>(std::strtoul(end + 1, nullptr, 10)) : 0u;
		}
		return spec;
	}();
	// The armed shader's binding range is remembered; afterwards every dispatch of any shader that
	// binds an overlapping range reads it back first (40 per range), so the first dispatch seeing
	// the garbage names the one before it as its writer.
	struct ScanRange {
		uint64_t address = 0;
		uint64_t size    = 0;
		uint32_t scans   = 0;
	};
	static std::vector<ScanRange> scan_ranges;
	if (readback_scan.first != 0) [[unlikely]] {
		const auto hash = input_info.stage.program->shader_hash;
		if (hash == readback_scan.first && readback_scan.second < bindings.buffer_sources.size()) {
			const auto& source = bindings.buffer_sources[readback_scan.second];
			if (source.size != 0 && source.size <= (1u << 20u) && scan_ranges.size() < 64 &&
			    std::none_of(scan_ranges.begin(), scan_ranges.end(),
			                 [&](const ScanRange& r) { return r.address == source.address; })) {
				scan_ranges.push_back({source.address, source.size, 0});
			}
		}
		for (auto& range: scan_ranges) {
			if (range.scans >= 40) {
				continue;
			}
			int binding = -1;
			for (size_t i = 0; i < bindings.buffer_sources.size(); i++) {
				const auto& b = bindings.buffer_sources[i];
				if (b.size != 0 && b.address < range.address + range.size && range.address < b.address + b.size) {
					binding = static_cast<int>(i);
					break;
				}
			}
			if (binding < 0) {
				continue;
			}
			range.scans++;
			m_context.GetBufferCache().ReadMemory(range.address, range.size, false);
			std::vector<float> values(range.size / 4);
			if (LibKernel::Memory::TryReadBacking(range.address, values.data(), values.size() * 4)) {
				uint32_t nan = 0, big = 0;
				for (uint32_t i = 1; i < values.size(); i++) {
					const float v = values[i];
					nan += std::isfinite(v) ? 0u : 1u;
					big += std::isfinite(v) && std::fabs(v) > 100.0f ? 1u : 0u;
				}
				std::printf("readback-scan: [0x%016" PRIx64 "+0x%llx] #%u before cs=%016llx binding %d "
				            "groups=%ux%ux%u nan=%u big=%u\n",
				            range.address, static_cast<unsigned long long>(range.size), range.scans,
				            static_cast<unsigned long long>(hash), binding, s_debug_groups[0],
				            s_debug_groups[1], s_debug_groups[2], nan, big);
				std::fflush(stdout);
			}
		}
	}
	RebindImages(bindings);
	BindSharedMemory(m_context, input_info, bindings);
	if (ImageUsersEnabled()) [[unlikely]] {
		PreparedBindings* const compute_stages[] {&bindings};
		NoteImageUsers(m_context.GetTextureCache(), compute_stages, {}, nullptr, 0,
		               input_info.stage.program->shader_hash);
	}
	const uint64_t prep_tick = m_context.GetCommandScheduler().CurrentTick();
	uint32_t       rebind_retries = 0;
	for (;;) {
		const uint64_t before_tick = m_context.GetCommandScheduler().CurrentTick();
		RebindBuffers(bindings);
		// cloud-32: if a ring wrap (m_stream_buffer / m_staging_buffer) inside RebindBuffers
		// submitted and completed before_tick, earlier stream slices in bindings were committed
		// under that completed tick and can be overwritten while this dispatch runs on the new
		// tick. Rebind once on the new tick so every slice is tagged with the recording tick.
		if (m_context.GetCommandScheduler().CurrentTick() == before_tick || rebind_retries >= 2u) {
			break;
		}
		rebind_retries++;
	}
	Cloud32MaybeDisableTrack(m_context, program, bindings);
	Cloud32TraceDispatch(m_context, "direct", program, bindings, thread_group_x, thread_group_y,
	                     thread_group_z, 0, prep_tick, m_context.GetCommandScheduler().CurrentTick(),
	                     rebind_retries);
	if (DrawResourcesEnabled()) [[unlikely]] {
		PreparedBindings* const compute_stages[] {&bindings};
		NoteDrawResources(m_context.GetTextureCache(), compute_stages, {}, nullptr, nullptr, 0,
		                  input_info.stage.program->shader_hash,
		                  m_context.GetCommandScheduler().CurrentTick());
	}

	g_draw_phases.EndStep();
	auto&      scheduler = m_context.GetCommandScheduler();
	AsyncSlice async_slice;
	async_slice.Begin(m_context, buffer, input_info.stage, bindings, pipeline, m_track_entries);
	FlushDeferredThreadCountDispatches(buffer, TcFlushReason::Direct);
	ChainDeps(buffer, input_info.stage, bindings);
	// The large shared memory buffer is reused by every dispatch: no chaining past one.
	const bool chain = ComputeChainEnabled() && bindings.shared_memory.buffer == nullptr;
	auto              vk_buffer        = chain ? buffer.ChainHandle() : buffer.Handle();
	PreparedBindings* descriptor_stage = &bindings;
	t_transit_in_chain = chain && buffer.ComputeChainPending(); // Image::Transit, KYTY_CHAIN_IMAGE_SKIP
	if (program.has_address_writes) {
		m_context.GetBufferCache().NoteAddressWrites(program.shader_hash);
	}
	CommitBindings(buffer, vk::PipelineBindPoint::eCompute, pipeline,
	               std::span {&descriptor_stage, 1u}, chain);
	t_transit_in_chain = false;
	if (DispatchBindingsEnabled()) [[unlikely]] {
		LogDispatchBindings(m_context, program, bindings);
	}
	// KYTY_DEBUG_DISPATCH_BUFFERS=<hex hash>: the storage buffers this shader's dispatches really
	// bind (host handle null or not, offset, range, guest source), first 400 dispatches.
	{
		static const uint64_t watch = [] {
			const char* text = KYTY_GETENV("KYTY_DEBUG_DISPATCH_BUFFERS");
			return text != nullptr ? std::strtoull(text, nullptr, 16) : 0ull;
		}();
		static uint32_t printed = 0;
		if (watch != 0 && program.shader_hash == watch && printed++ < 400) [[unlikely]] {
			std::string text = fmt::format("dispatch-buffers: cs {:016x} groups={}x{}x{} buffers={} "
			                               "wave={} submission={}\n",
			                               watch, thread_group_x, thread_group_y, thread_group_z,
			                               bindings.buffers.size(), program.wave_size,
			                               g_debug_submission_seq.load(std::memory_order_relaxed));
			for (size_t i = 0; i < bindings.buffers.size(); i++) {
				const auto& info   = bindings.buffers[i];
				const auto  source = i < bindings.buffer_sources.size() ? bindings.buffer_sources[i]
				                                                       : PreparedBindings::BufferSource {};
				auto&       cache  = m_context.GetBufferCache();
				const char* memory = "copy";
				if (cache.IsBufferHandle(source.id, info.buffer)) {
					memory = cache.GetBuffer(source.id).IsDeviceLocal() ? "vram" : "SYSTEM-RAM";
				}
				text += fmt::format("  [{}] handle={} offset=0x{:x} range=0x{:x} guest=0x{:x}+0x{:x} mem={}\n", i,
				                    info.buffer ? "set" : "NULL", info.offset, info.range, source.address,
				                    source.size, memory);
			}
			std::fwrite(text.data(), 1, text.size(), stdout);
			std::fflush(stdout);
		}
	}
	// Still pending: nothing but dispatches since the previous one, and no guest synchronization.
	const bool continues_chain = chain && buffer.ComputeChainPending();
	if (chain) {
		NoteComputeChain(continues_chain);
	}
	bool has_storage_writes = bindings.shared_memory.buffer != nullptr ||
	    HasShaderBufferWrites(input_info.stage);
	has_storage_writes =
	    std::any_of(program.info.images.begin(), program.info.images.end(),
	                [](const auto& image) {
		                return image.written &&
		                       image.resource_class ==
		                           ShaderRecompiler::IR::ImageResourceClass::Storage;
	                }) ||
	    has_storage_writes;
	// cloud-21b: inside an async slice (possibly a compute-only queue family) the cross-queue
	// semaphores already order the work; graphics-stage barriers there are invalid
	// (VUID-vkCmdPipelineBarrier-srcStageMask-04094 / dstStageMask-04095).
	const bool recording_async = scheduler.RecordingAsync();
	// The barrier of a GDS binding (CommitBindings) also waits for all earlier graphics, copy and compute work.
	if (bindings.gds.buffer != nullptr && !recording_async) {
		buffer.NoteEarlierWorkOrdered();
	}
	// Inside a chain only when the game's order before it has no barrier yet (chainOrder.h).
	const bool order_owed = continues_chain && buffer.GameOrderOwed() && ChainFlushOrderOn();
	if (has_storage_writes && (!continues_chain || order_owed) && !recording_async) {
		// A host fence used to serialize every dispatch. Preserve its read-before-write ordering
		// while allowing the queue to execute asynchronously.
		DrainStats::NoteBarrier(order_owed ? "dispatch write-hazard in chain" : "dispatch write-hazard",
		                        vk::PipelineStageFlagBits::eAllCommands,
		                        vk::PipelineStageFlagBits::eComputeShader);
		ShaderWriteHazardBarrier(vk_buffer, vk::PipelineStageFlagBits::eComputeShader);
		buffer.NoteEarlierWorkOrdered();
		if (order_owed) {
			g_chain_order_counts.barriers_added++; // Later flushes of the chain are recorded as before.
		} else {
			buffer.MarkChainFenced();
		}
	}
	const bool full_barriers = DebugFullBarriers();
	if (full_barriers || StepWatched()) [[unlikely]] {
		if (full_barriers ||
		    (Cloud32Debug().barrier && program.shader_hash == Cloud32DebugConfig::TargetShader)) {
			m_context.GetCommandScheduler().EndRendering();
			RecordFullBarrier(vk_buffer);
		}
		GtWhere::Mark(GtWhere::Commands);
	}
	GpuZones::Mark(vk_buffer,
	               DrainStats::t_async_compute ? DrainStats::Zone::GameDispatchAsync
	                                           : DrainStats::Zone::GameDispatch,
	               input_info.stage.program->shader_hash);
	vk_buffer.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline.pipeline);
	vk_buffer.dispatch(thread_group_x, thread_group_y, thread_group_z);
	Common::DebugCounters::Add(Common::DebugCounters::Counter::Dispatches);
	if (FrameCensus::Taking()) [[unlikely]] { // KYTY_GT_WHERE
		FrameCensus::g_census.Now().Add({.shader = program.shader_hash, .groups = uint64_t {thread_group_x} * thread_group_y * thread_group_z, .ring = DrainStats::t_async_compute});
	}

	// The removed host fence also ordered read-only dispatches before later writers.
	// An async slice ends right after this dispatch with a semaphore signal (SubmitToQueues).
	if (recording_async) {
	} else if (chain) {
		buffer.ContinueComputeChain();
		NoteChainWrites(buffer, input_info.stage);
	} else {
		DrainStats::NoteBarrier("dispatch access (unchained)", vk::PipelineStageFlagBits::eComputeShader,
		                        vk::PipelineStageFlagBits::eAllCommands);
		ShaderAccessBarrier(vk_buffer, vk::PipelineStageFlagBits::eComputeShader);
	}
	m_context.GetBufferCache().OnCommandRecorded();
	// KYTY_DEBUG_DUMP_AT_CS=<hash> (the title black tiles): the KYTY_DEBUG_DUMP_IMAGES list is written right
	// after this shader's dispatch in filmed frames, while the game's reused memory still holds them.
	static const std::vector<uint64_t> dump_at_cs = [] {
		std::vector<uint64_t> list;
		for (const char* text = KYTY_GETENV("KYTY_DEBUG_DUMP_AT_CS"); text != nullptr && *text != '\0';) {
			char*      end   = nullptr;
			const auto value = std::strtoull(text, &end, 16);
			if (end == text) break;
			list.push_back(value);
			text = *end == ',' ? end + 1 : nullptr;
		}
		return list;
	}();
	if (!dump_at_cs.empty() && std::ranges::find(dump_at_cs, input_info.stage.program->shader_hash) != dump_at_cs.end())
	    [[unlikely]] {
		static std::atomic<uint32_t> hits {0};
		if (hits.fetch_add(1, std::memory_order_relaxed) < 6) {
			std::printf("dump-at-cs hit: cs %016" PRIx64 "\n", input_info.stage.program->shader_hash);
			std::fflush(stdout);
		}
		{
			std::vector<ImageId> bound;
			for (const auto& b: bindings.images) {
				bound.push_back(b.image_id);
			}
			m_context.GetTextureCache().DebugDumpListedNow(bound);
		}
	}
	// KYTY_DEBUG_CS_PICTURES=<hash>[:<n>] (issue #43: a card on which the last compute step of the frame writes one
	// diagonal line): at that compute shader's n-th dispatch (default 300, some seconds after it first runs) the
	// images it had bound are saved once as PNG files in _Pictures: what went into the step and what came out.
	// A player can attach them to a report like any picture; the log lists them (cs-pictures:).
	struct CsPictures {
		uint64_t hash = 0;
		uint32_t nth  = 300;
	};
	static const CsPictures cs_pictures = [] {
		CsPictures  result;
		const char* text = KYTY_GETENV("KYTY_DEBUG_CS_PICTURES");
		if (text != nullptr && *text != '\0') {
			char* end   = nullptr;
			result.hash = std::strtoull(text, &end, 16);
			if (end != nullptr && *end == ':') {
				result.nth = std::max<uint32_t>(static_cast<uint32_t>(std::strtoul(end + 1, nullptr, 10)), 1u);
			}
		}
		return result;
	}();
	if (cs_pictures.hash != 0 && input_info.stage.program->shader_hash == cs_pictures.hash) [[unlikely]] {
		static std::atomic<uint32_t> dispatches {0};
		if (dispatches.fetch_add(1, std::memory_order_relaxed) + 1 == cs_pictures.nth) {
			std::vector<ImageId> bound;
			for (const auto& b: bindings.images) {
				bound.push_back(b.image_id);
			}
			m_context.GetTextureCache().DebugSavePictures(bound, cs_pictures.hash);
		}
	}
	ResetBindings();
	return true;
}

bool RenderExecutor::DispatchIndirect(uint64_t submit_id, CommandBuffer& buffer,
                                      uint64_t args_addr, uint32_t mode, bool may_defer,
                                      bool may_defer_reads) {
	EXIT_IF(buffer.IsInvalid() || args_addr == 0 || (args_addr & 3u) != 0);
	// Arguments in threads: a one-thread pass turns them into group counts on the GPU
	// (DispatchThreadGroups) and the dispatch reads those.
	const bool thread_dimensions = (mode & Pm4::COMPUTE_DISPATCH_INITIATOR_USE_THREAD_DIMENSIONS) != 0;
	m_context.GetCommandScheduler().PopPendingOperations(false);
	m_context.GetBufferCache().StampGpuWrites();
	m_context.GetTextureCache().BeginBindings();
	buffer.SetDebugInfo(static_cast<uint32_t>(CommandBufferDebugOp::DispatchIndirect), submit_id,
	                    static_cast<uint32_t>(args_addr), static_cast<uint32_t>(args_addr >> 32u),
	                    0, mode, buffer.GetShaders().GetCs().cs_regs.data_addr);
	s_debug_args = args_addr;
	Common::LockGuard lock = [&] {
		KYTY_PROFILER_BLOCK("DispatchIndirect::Lock");
		return Common::LockGuard(m_context.GetMutex());
	}();
	GtWhere::Mark(GtWhere::LookUp);
	// KYTY_SKIP_EMPTY_INDIRECT=1: arguments the CPU wrote (no GPU-written byte) that ask for no
	// groups run nothing, so neither the program nor its bindings are prepared (upstream
	// be5915c24). Off by default: it trusts the GPU-written tracking of the arguments, and the
	// first the title run with it (prof1, user fighting) showed exploding vertices on a fighter's
	// shorts (cloth); the cause is not proven.
	static const bool skip_empty = [] {
		const char* text = KYTY_GETENV("KYTY_SKIP_EMPTY_INDIRECT");
		return text != nullptr && text[0] == '1';
	}();
	if (vk::DispatchIndirectCommand args {}; skip_empty &&
	    !m_context.GetBufferCache().HasGpuDirtyBytes(args_addr, sizeof(args)) &&
	    LibKernel::Memory::TryReadBacking(args_addr, &args, sizeof(args)) &&
	    (args.x == 0 || args.y == 0 || args.z == 0)) {
		return true;
	}
	const auto& cs_regs = buffer.GetShaders().GetCs();
	if (cs_regs.cs_regs.data_addr == 0) {
		return true;
	}
	ShaderComputeInputInfo input_info {};
	input_info.dispatch_thread_dimensions = thread_dimensions;
	// KYTY_DEFER_DIRTY_READS: as in DispatchDirect (the title in Pro mode's one drain a fight frame: this
	// lookup read +0x16c8 of a 16 MiB object block, written by the dispatch just before).
	if (may_defer_reads && m_context.GetBufferCache().DeferDirtyReads(cs_regs.cs_regs.data_addr) != 0) {
		return false;
	}
	const BufferCache::ReadSiteScope read_site(may_defer_reads ? cs_regs.cs_regs.data_addr : 0);
	const auto compute_program = [&] {
		KYTY_PROFILER_BLOCK("DispatchIndirect::GetComputeProgram");
		DrainStats::SlowLookupTimer compile_timer(DrainStats::Kind::ShaderCompile);
		return m_context.GetPipelineCache().GetComputeProgram(
		    cs_regs, buffer.GetRegisters().GetShaderRegisters(), input_info, ProgramWait::Wait,
		    nullptr, thread_dimensions ? nullptr : &mode);
	}();
	g_draw_phases.BeginStep();
	if (!compute_program) {
		// Temporary until RT is implemented.
		return true;
	}
	// Nothing is recorded or bound before this point, so the packet can run again later.
	if (may_defer && !m_context.GetPipelineCache().ComputePipelineReady(input_info, compute_program)) {
		return false;
	}
	if (DebugSkipShader(input_info.stage.program->shader_hash, DebugShaderKind::Compute))
	    [[unlikely]] {
		return true;
	}
	// The group counts' slot, reserved before recording starts: the ring can wait and restart the
	// scheduler (as for the mesh-draw records in ExecutePreparedDraw).
	auto&          records     = m_context.GetBufferCache().GetDrawRecordBuffer();
	const uint64_t prep_tick   = m_context.GetCommandScheduler().CurrentTick();
	uint64_t       groups_slot = 0;
	auto           reserve_groups_slot = [&] {
		if (!thread_dimensions) {
			return;
		}
		KYTY_PROFILER_BLOCK("DispatchIndirect::RecordsMap");
		const auto [mapped, offset] = records.Map(DispatchThreadGroups::OutputSize, 64);
		EXIT_IF(mapped == nullptr);
		records.Commit();
		groups_slot = offset;
		if (m_dispatch_groups == nullptr) {
			m_dispatch_groups = std::make_unique<DispatchThreadGroups>(m_context.GetGraphics(),
			                                                           m_context.GetCommandScheduler());
		}
	};
	reserve_groups_slot();
	PassCensus::NoteEnd(PassCensus::EndReason::Dispatch);
	NoteDispatchPassBreak(buffer.IsRendering());
	buffer.EndRendering();
	SyncHtileReads(input_info);
	auto& pipeline = [&]() -> PipelineCache::Pipeline& {
		DrainStats::SlowLookupTimer create_timer(DrainStats::Kind::PipelineCreate);
		return m_context.GetPipelineCache().GetComputePipeline(input_info, compute_program);
	}();
	LastWork::FirstUse(pipeline.used, LastWork::Dispatch, input_info.stage.program->shader_hash);
	static const bool compute_stage_records = [] {
		const char* text = KYTY_GETENV("KYTY_COMPUTE_STAGE_RECORDS");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	auto& bindings =
	    compute_stage_records ? StageRecord(2, input_info.stage, m_compute_bindings) : m_compute_bindings;
	DrainStats::t_binding_shader = input_info.stage.program->shader_hash;
	PrepareBindings(input_info.stage, bindings);
	FindBuffers(bindings);
	DebugDumpDispatchInputs(m_context, input_info.stage);
	DebugWatchBaseChanges(m_context, input_info.stage);
	const auto& program = *input_info.stage.program;
	{
		std::array<uint32_t, 3> groups {};
		LibKernel::Memory::TryReadBacking(args_addr, groups.data(), sizeof(groups));
		DebugCheckBvh(program, *input_info.stage.resources, groups.data());
		if (StampTraceEnabled()) [[unlikely]] {
			StampTraceDispatch(program.shader_hash);
		}
	}
	if (program.info.uses_dma) {
		PrefetchBvhs(m_context.GetBufferCache(), *input_info.stage.resources);
		PrefetchSort(m_context, program.shader_hash, *input_info.stage.resources);
		m_context.PrepareBda();
		NoteBdaShader(program.shader_hash);
	}
	if (program.shader_hash == 0x380bb9d636390baeull && BvhCheckEnabled()) [[unlikely]] {
		static uint32_t described = 0;
		const auto&     user      = input_info.stage.resources->user_data;
		std::array<uint32_t, 12> table {};
		if (described++ % 25u == 0u && user.size() >= 2u &&
		    LibKernel::Memory::TryReadBacking(user[0] | (uint64_t {user[1]} << 32u), table.data(),
		                                      sizeof(table))) {
			m_context.GetBufferCache().DebugDescribePage((table[10] | (uint64_t {table[11]} << 32u)) +
			                                             0x100u);
		}
	}
	BindSharedMemory(m_context, input_info, bindings, true, thread_dimensions);
	RebindImages(bindings);
	if (ImageUsersEnabled()) [[unlikely]] {
		PreparedBindings* const compute_stages[] {&bindings};
		NoteImageUsers(m_context.GetTextureCache(), compute_stages, {}, nullptr, 0,
		               input_info.stage.program->shader_hash);
	}
	// Acquiring arguments can merge cache buffers; finalize shader bindings afterward.
	Buffer*  args_buffer    = nullptr;
	uint64_t args_offset    = 0;
	uint32_t rebind_retries = 0;
	for (;;) {
		const uint64_t before_tick = m_context.GetCommandScheduler().CurrentTick();
		{
			KYTY_PROFILER_BLOCK("DispatchIndirect::ObtainArgs");
			std::tie(args_buffer, args_offset) = m_context.GetBufferCache().ObtainBuffer(
			    args_addr, sizeof(vk::DispatchIndirectCommand), false);
		}
		EXIT_IF(args_buffer == nullptr || (args_offset & 3u) != 0);
		RebindBuffers(bindings);
		// cloud-32: if a ring wrap during RebindImages, ObtainArgs, or RebindBuffers advanced the
		// tick, groups_slot and earlier stream slices belong to the completed tick. Re-reserve
		// groups_slot and re-acquire args/bindings on the current tick.
		const uint64_t after_tick = m_context.GetCommandScheduler().CurrentTick();
		if ((after_tick == before_tick && (rebind_retries > 0u || after_tick == prep_tick)) ||
		    rebind_retries >= 2u) {
			break;
		}
		rebind_retries++;
		reserve_groups_slot();
	}
	Cloud32MaybeDisableTrack(m_context, program, bindings);
	{
		vk::DispatchIndirectCommand diag_args {};
		// (One test for both: KYTY_DEBUG_CLOUD32, and the thread's place for KYTY_GT_WHERE.)
		static const bool watched = Cloud32Debug().trace || GtWhere::On();
		if (watched) [[unlikely]] {
			GtWhere::Mark(GtWhere::Caches);
			if (Cloud32Debug().trace) {
				(void)LibKernel::Memory::TryReadBacking(args_addr, &diag_args, sizeof(diag_args));
			}
		}
		Cloud32TraceDispatch(m_context, thread_dimensions ? "indirect-td" : "indirect", program,
		                     bindings, diag_args.x, diag_args.y, diag_args.z, args_addr, prep_tick,
		                     m_context.GetCommandScheduler().CurrentTick(), rebind_retries);
	}
	// cloud-21c: decide whether this dispatch may be deferred BEFORE its thread-count conversion is
	// recorded, and flush earlier deferred dispatches first whenever it may not (a conversion or a
	// non-deferred dispatch must never run ahead of them: the 430 ms stalls of 2026-12-07).
	const bool tcbatch_on          = ThreadCountBatchOn();
	const bool thread_count_merged = thread_dimensions && ThreadCountMergeOn() && ComputeChainEnabled();
	const bool chain_candidate     = ComputeChainEnabled() && bindings.shared_memory.buffer == nullptr;
	const bool may_try_defer       = thread_count_merged && chain_candidate && tcbatch_on &&
	                           !DispatchBindingsEnabled() && !DebugFullBarriers() && LaterAccessEnabled() &&
	                           input_info.stage.resources->specialization_reads.empty();
	thread_local std::vector<std::pair<uint64_t, uint64_t>> tc_writes;
	tc_writes.clear();
	const char* tc_why = nullptr;
	const bool  writes_tracked =
	    !may_try_defer || CollectDeferredTcWrites(m_context, input_info.stage, bindings, tc_writes, &tc_why);
	const bool trusted   = may_try_defer && !writes_tracked && ThreadCountBatchTrustChain();
	const bool can_defer = may_try_defer && (writes_tracked || trusted);
	// What happened to this thread-count dispatch, for the threadcount-batch-shader lines.
	const char* tc_outcome = !thread_dimensions                                               ? nullptr
	                         : !tcbatch_on                                                     ? "off"
	                         : !thread_count_merged                                            ? "not:no-merge"
	                         : !chain_candidate                                                ? "not:shared-memory"
	                         : !input_info.stage.resources->specialization_reads.empty()       ? "not:spec-reads"
	                         : !may_try_defer                                                  ? "not:debug-switch"
	                         : trusted         ? "deferred:trusted-untracked"
	                         : !writes_tracked ? (tc_why != nullptr ? tc_why : "untracked:?")
	                                           : "deferred";
	if (!g_deferred_tc_batch.items.empty() && g_deferred_tc_batch.owner != &buffer) {
		FlushDeferredThreadCountDispatches(*g_deferred_tc_batch.owner, TcFlushReason::Other);
	}
	if (!thread_dimensions) {
		FlushDeferredThreadCountDispatches(buffer, TcFlushReason::NonThreadCount);
	} else if (!tcbatch_on) {
		FlushDeferredThreadCountDispatches(buffer, TcFlushReason::Other);
	} else if (!writes_tracked && !trusted) {
		FlushDeferredThreadCountDispatches(buffer, TcFlushReason::Untracked);
	} else if (!can_defer) {
		FlushDeferredThreadCountDispatches(buffer, TcFlushReason::Other);
	} else if (buffer.ChainDeferred()) {
		FlushDeferredThreadCountDispatches(buffer, TcFlushReason::GuestFlush);
	} else if (g_deferred_tc_batch.OverlapsWrite(args_addr, sizeof(vk::DispatchIndirectCommand))) {
		FlushDeferredThreadCountDispatches(buffer, TcFlushReason::ArgsOverlap);
	}
	BdaCaptureState bda_capture {};
	const bool capture_bda =
	    ShouldCaptureBdaDispatch(program.shader_hash, bda_capture.dispatch_index);
	const bool will_defer = can_defer && !capture_bda && ComputeChainEnabled() &&
	                        bindings.shared_memory.buffer == nullptr;
	const bool coalesce_tc = will_defer && ThreadCountBarrierCoalesceOn();
	bool       tc_fences   = false; // Its first barrier waits for every stage before compute goes on.
	if (thread_dimensions) {
		// The pass also writes the thread counts into the uploaded shader data, as DispatchDirect
		// fills the dispatch thread extent (shader data with an extent is never push data).
		const auto extent_dword = program.bindings.dispatch_thread_dword;
		const bool with_extent  = extent_dword != ShaderRecompiler::IR::PushData::NoStart;
		EXIT_IF(with_extent &&
		        (program.bindings.UsesPushData() || bindings.shader_data_buffer.buffer == nullptr));
		// Before the dispatch's bindings: the pass binds its own pipeline and pushed set. With
		// KYTY_GPU_ZONES its GPU time is zone mesh-args, key 7d1.
		const auto tc_cmd = thread_count_merged ? buffer.ChainHandle() : buffer.Handle();
		GpuZones::Mark(tc_cmd, DrainStats::Zone::MeshArgs, 0x7d1);
		const bool tc_in_chain_on = TcInChainOn();
		const bool tc_in_chain_skip =
		    tc_in_chain_on && thread_count_merged && chain_candidate && !coalesce_tc &&
		    !buffer.ChainDeferred() && buffer.ComputeChainPending() &&
		    t_tc_args_visible_buf == &buffer &&
		    buffer.IndirectArgsVisible(args_addr, sizeof(vk::DispatchIndirectCommand));
		if (tc_in_chain_on && thread_count_merged && chain_candidate && !coalesce_tc) {
			NoteTcInChain(tc_in_chain_skip);
		}
		const bool emit_before =
		    (!coalesce_tc || g_deferred_tc_batch.items.empty()) && !tc_in_chain_skip;
		const bool emit_after = !coalesce_tc;
		m_dispatch_groups->Record(tc_cmd, *args_buffer, args_offset, records, groups_slot,
		                          {cs_regs.cs_regs.num_thread_x, cs_regs.cs_regs.num_thread_y,
		                           cs_regs.cs_regs.num_thread_z},
		                          with_extent ? bindings.shader_data_buffer : vk::DescriptorBufferInfo {},
		                          extent_dword, LdsGroups(input_info, bindings), program.shader_hash,
		                          thread_count_merged, emit_before, emit_after);
		// (KYTY_TC_BARRIER_NARROW leaves the render target stages out.)
		if (emit_before && !TcBarrierNarrowOn()) {
			buffer.NoteEarlierWorkOrdered();
			tc_fences = thread_count_merged;
		}
		if (tc_in_chain_on && emit_before && thread_count_merged && chain_candidate) {
			buffer.SetIndirectArgsVisible();
			t_tc_args_visible_buf = &buffer;
		}
		if (coalesce_tc) {
			g_deferred_tc_batch.need_post_barrier = true;
			g_deferred_tc_batch.post_with_extent  = g_deferred_tc_batch.post_with_extent || with_extent;
		}
	}
	if (DrawResourcesEnabled()) [[unlikely]] {
		PreparedBindings* const compute_stages[] {&bindings};
		NoteDrawResources(m_context.GetTextureCache(), compute_stages, {}, nullptr, nullptr, 0,
		                  input_info.stage.program->shader_hash,
		                  m_context.GetCommandScheduler().CurrentTick());
	}
	if (capture_bda) [[unlikely]] {
		bda_capture.shader_hash = program.shader_hash;
		BeginBdaCapture(m_context, bda_capture, *args_buffer, args_offset, records, groups_slot,
		                bindings, thread_dimensions, cs_regs.cs_regs.num_thread_x,
		                cs_regs.cs_regs.num_thread_y, cs_regs.cs_regs.num_thread_z);
	}
	auto& dispatch_buf = bda_capture.active ? m_context.GetCommandScheduler().Current() : buffer;
	g_draw_phases.EndStep();
	// KYTY_HAIR_QUEUE: the last job of the hair stage. (Thread counts need a pass of ours first.)
	AsyncSlice async_slice;
	if (HairQueueMode() != HairQueue::Off && !thread_dimensions && !bda_capture.active) [[unlikely]] {
		async_slice.Begin(m_context, buffer, input_info.stage, bindings, pipeline, m_track_entries,
		                  {args_buffer->Handle(), args_offset, sizeof(vk::DispatchIndirectCommand)});
	}
	const bool recording_async = m_context.GetCommandScheduler().RecordingAsync();
	ChainDeps(dispatch_buf, input_info.stage, bindings, args_addr);
	const bool chain = !bda_capture.active && ComputeChainEnabled() && bindings.shared_memory.buffer == nullptr;
	// After ChainDeps, which forgets the mark when it starts a chain. Only a chain flush can have been recorded since
	// that barrier.
	if (tc_fences && chain && ThreadCountFenceOn() && !dispatch_buf.ChainFenced()) {
		dispatch_buf.MarkChainFenced();
		g_chain_order_counts.thread_count_fence++;
	}
	if (program.has_address_writes) {
		m_context.GetBufferCache().NoteAddressWrites(program.shader_hash);
	}
	// KYTY_THREADCOUNT_BATCH: record this dispatch later, together with the chain's other
	// thread-count dispatches (FlushDeferredThreadCountDispatches; Handle() flushes first).
	if (can_defer && chain) {
		g_deferred_tc_batch.writes.insert(g_deferred_tc_batch.writes.end(), tc_writes.begin(), tc_writes.end());
		g_deferred_tc_batch.owner = &dispatch_buf;
		// The bindings point at input_info.stage (this function's local) and through it at the
		// program cache's per-shader resource snapshot, which the shader's next dispatch overwrites
		// (the crash of 2026-12-07: CommitBindings read a dead stage). The deferred dispatch owns
		// copies of all three; heap-held so that moving the item keeps the pointers.
		struct Saved {
			ShaderRecompiler::IR::CompiledShaderInfo program;
			ShaderRecompiler::IR::ResourceSnapshot   resources;
			ShaderStageRuntime                       runtime;
			PreparedBindings                         bindings;
		};
		auto saved               = std::make_unique<Saved>(Saved {*input_info.stage.program,
		                                                          *input_info.stage.resources, {}, bindings});
		saved->runtime           = {.program = &saved->program, .resources = &saved->resources};
		saved->bindings.runtime  = &saved->runtime;
		g_deferred_tc_batch.items.emplace_back(
		    [this, &dispatch_buf, &pipeline, saved = std::move(saved),
		     indirect_buf = records.Handle(), groups_slot, shader_hash = program.shader_hash,
		     is_async = DrainStats::t_async_compute]() mutable {
			    PreparedBindings* stage = &saved->bindings;
			    t_transit_in_chain      = dispatch_buf.ComputeChainPending();
			    // It may be flushed while another ring is processed (KYTY_HAIR_QUEUE asks whose it is).
			    const bool ring = std::exchange(DrainStats::t_async_compute, is_async);
			    CommitBindings(dispatch_buf, vk::PipelineBindPoint::eCompute, pipeline,
			                   std::span {&stage, 1u}, true);
			    DrainStats::t_async_compute = ring;
			    t_transit_in_chain = false;
			    const auto vk_buf  = dispatch_buf.ChainHandle();
			    GpuZones::Mark(vk_buf,
			                   is_async ? DrainStats::Zone::GameDispatchAsync
			                            : DrainStats::Zone::GameDispatch,
			                   shader_hash);
			    vk_buf.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline.pipeline);
			    vk_buf.dispatchIndirect(indirect_buf, groups_slot);
			    Common::DebugCounters::Add(Common::DebugCounters::Counter::Dispatches);
			    if (FrameCensus::Taking()) [[unlikely]] {
				    FrameCensus::g_census.Now().Add({.shader = shader_hash, .indirect = true, .ring = is_async});
			    }
		    });
		dispatch_buf.ContinueComputeChain();
		NoteChainWrites(dispatch_buf, input_info.stage);
		m_context.GetBufferCache().OnCommandRecorded();
		NoteTcBatchDispatch(true, false, program.shader_hash, tc_outcome);
		ResetBindings();
		return true;
	}
	NoteTcBatchDispatch(false, may_try_defer && !writes_tracked, program.shader_hash,
	                    tc_outcome != nullptr && can_defer ? "not:bda-capture" : tc_outcome);
	PreparedBindings* descriptor_stage = &bindings;
	t_transit_in_chain = chain && dispatch_buf.ComputeChainPending(); // Image::Transit, KYTY_CHAIN_IMAGE_SKIP
	CommitBindings(dispatch_buf, vk::PipelineBindPoint::eCompute, pipeline,
	               std::span {&descriptor_stage, 1u}, chain);
	t_transit_in_chain = false;
	if (DispatchBindingsEnabled()) [[unlikely]] {
		LogDispatchBindings(m_context, program, bindings);
	}
	const bool continues_chain = chain && dispatch_buf.ComputeChainPending();
	if (chain) {
		NoteComputeChain(continues_chain);
	}
	const auto vk_buffer = chain ? dispatch_buf.ChainHandle() : dispatch_buf.Handle();
	const bool has_storage_writes = bindings.shared_memory.buffer != nullptr ||
	    HasShaderBufferWrites(input_info.stage) ||
	    std::any_of(program.info.images.begin(), program.info.images.end(), [](const auto& image) {
		    return image.written && image.resource_class ==
		                                ShaderRecompiler::IR::ImageResourceClass::Storage;
	    });
	// The barrier of a GDS binding (CommitBindings) also waits for all earlier graphics, copy and compute work.
	if (bindings.gds.buffer != nullptr && !recording_async) {
		buffer.NoteEarlierWorkOrdered();
	}
	// In an async buffer the semaphores order the work, the arguments included (see DispatchDirect).
	// (Inside a chain nothing is owed here: the arguments' or the thread-count pass's barrier waits for earlier work.)
	if (has_storage_writes && !continues_chain && !thread_count_merged && !recording_async) {
		DrainStats::NoteBarrier("dispatch write-hazard", vk::PipelineStageFlagBits::eAllCommands,
		                        vk::PipelineStageFlagBits::eComputeShader);
		ShaderWriteHazardBarrier(vk_buffer, vk::PipelineStageFlagBits::eComputeShader);
		buffer.NoteEarlierWorkOrdered();
		buffer.MarkChainFenced();
	}
	// The dispatch reads its group counts from the conversion pass's slot when the arguments are
	// thread counts; the pass's own barrier already made them visible to indirect reads. With
	// KYTY_LATER_ACCESS barriers to all commands leave indirect-argument reads out, so this one
	// covers every earlier write (whether or not the in-run A/B has the masks off); thread-count
	// dispatches, whose slot only the pass writes, then go without it.
	const bool later = LaterAccessEnabled();
	// KYTY_INDIRECT_IN_CHAIN: the barrier recorded before an earlier dispatch of this chain still
	// covers these arguments.
	const auto in_chain = thread_dimensions    ? InChain::ThreadCounts
	                      : !continues_chain    ? InChain::NotChained
	                      : !IndirectInChainOn() ? InChain::Off
	                      : !buffer.IndirectArgsVisible(args_addr, sizeof(vk::DispatchIndirectCommand))
	                          ? InChain::NotCovered
	                          : InChain::Skipped;
	const bool args_covered = in_chain == InChain::Skipped;
	NoteIndirectInChain(in_chain);
	if (!(thread_dimensions && later) && !args_covered && !recording_async) {
		vk::MemoryBarrier barrier {};
		const bool narrow_args = TcBarrierNarrowOn();
		constexpr vk::PipelineStageFlags kExactBufferWriteStages =
		    vk::PipelineStageFlagBits::eVertexShader |
		    vk::PipelineStageFlagBits::eTessellationControlShader |
		    vk::PipelineStageFlagBits::eTessellationEvaluationShader |
		    vk::PipelineStageFlagBits::eGeometryShader |
		    vk::PipelineStageFlagBits::eFragmentShader |
		    vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTransfer;
		barrier.srcAccessMask =
		    narrow_args ? (vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eTransferWrite)
		    : later     ? vk::AccessFlags {vk::AccessFlagBits::eMemoryWrite}
		                : (vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eTransferWrite);
		barrier.dstAccessMask = vk::AccessFlagBits::eIndirectCommandRead;
		const auto source_stages =
		    narrow_args ? kExactBufferWriteStages
		    : later     ? vk::PipelineStageFlags {vk::PipelineStageFlagBits::eAllCommands}
		                : vk::PipelineStageFlags {vk::PipelineStageFlagBits::eAllGraphics |
		                                          vk::PipelineStageFlagBits::eComputeShader |
		                                          vk::PipelineStageFlagBits::eTransfer};
		if (narrow_args) {
			NoteTcArgsNarrow();
		}
		DrainStats::NoteBarrier("dispatch-indirect args", source_stages,
		                        vk::PipelineStageFlagBits::eDrawIndirect);
		vk_buffer.pipelineBarrier(source_stages, vk::PipelineStageFlagBits::eDrawIndirect, {}, 1,
		                          &barrier, 0, nullptr, 0, nullptr);
		// A wait before the draw-indirect stage is one before the compute stage of later dispatches as well.
		if (!narrow_args) {
			buffer.NoteEarlierWorkOrdered();
		}
		// Only a chain keeps the mark: a dispatch outside it leaves no pending barrier, so the
		// game's next flush point would not end the mark.
		if (chain) {
			buffer.SetIndirectArgsVisible();
			t_tc_args_visible_buf = nullptr;
		}
	}
	const bool full_barriers = DebugFullBarriers();
	if (full_barriers || StepWatched()) [[unlikely]] {
		if (full_barriers ||
		    (Cloud32Debug().barrier && program.shader_hash == Cloud32DebugConfig::TargetShader)) {
			m_context.GetCommandScheduler().EndRendering();
			RecordFullBarrier(vk_buffer);
		}
		GtWhere::Mark(GtWhere::Commands);
	}
	GpuZones::Mark(vk_buffer,
	               DrainStats::t_async_compute ? DrainStats::Zone::GameDispatchAsync
	                                           : DrainStats::Zone::GameDispatch,
	               input_info.stage.program->shader_hash);
	vk_buffer.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline.pipeline);
	if (thread_dimensions) {
		vk_buffer.dispatchIndirect(records.Handle(), groups_slot);
	} else {
		vk_buffer.dispatchIndirect(args_buffer->Handle(), args_offset);
	}
	Common::DebugCounters::Add(Common::DebugCounters::Counter::Dispatches);
	if (FrameCensus::Taking()) [[unlikely]] {
		FrameCensus::g_census.Now().Add({.shader = program.shader_hash, .indirect = true, .ring = DrainStats::t_async_compute});
	}
	if (recording_async) {
	} else if (chain) {
		buffer.ContinueComputeChain();
		NoteChainWrites(buffer, input_info.stage);
	} else {
		DrainStats::NoteBarrier("dispatch access (unchained)", vk::PipelineStageFlagBits::eComputeShader,
		                        vk::PipelineStageFlagBits::eAllCommands);
		ShaderAccessBarrier(vk_buffer, vk::PipelineStageFlagBits::eComputeShader);
	}
	m_context.GetBufferCache().OnCommandRecorded();
	if (bda_capture.active) [[unlikely]] {
		FinishBdaCapture(m_context, bda_capture);
	}
	// KYTY_DEBUG_DUMP_AT_CS=<hash> (the title black tiles): the KYTY_DEBUG_DUMP_IMAGES list is written right
	// after this shader's dispatch in filmed frames, while the game's reused memory still holds them.
	static const std::vector<uint64_t> dump_at_cs = [] {
		std::vector<uint64_t> list;
		for (const char* text = KYTY_GETENV("KYTY_DEBUG_DUMP_AT_CS"); text != nullptr && *text != '\0';) {
			char*      end   = nullptr;
			const auto value = std::strtoull(text, &end, 16);
			if (end == text) break;
			list.push_back(value);
			text = *end == ',' ? end + 1 : nullptr;
		}
		return list;
	}();
	if (!dump_at_cs.empty() && std::ranges::find(dump_at_cs, input_info.stage.program->shader_hash) != dump_at_cs.end())
	    [[unlikely]] {
		static std::atomic<uint32_t> hits {0};
		if (hits.fetch_add(1, std::memory_order_relaxed) < 6) {
			std::printf("dump-at-cs hit: cs %016" PRIx64 "\n", input_info.stage.program->shader_hash);
			std::fflush(stdout);
		}
		{
			std::vector<ImageId> bound;
			for (const auto& b: bindings.images) {
				bound.push_back(b.image_id);
			}
			m_context.GetTextureCache().DebugDumpListedNow(bound);
		}
	}
	ResetBindings();
	return true;
}

} // namespace Libs::Graphics
