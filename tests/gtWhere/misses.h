// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// What the "gt-buffers:" and "gt-draw:" lines count: the engine's own lines (gt_misses_cut.inc, made by cut.cmake) for the look-up of a shader's
// buffer, for making and dropping Buffers, for the target chain and for the memory of a color slot, with stand-ins for what they ask.
// Included by GtWhereTests.cpp, in namespace Libs::Graphics.
#undef LOGF
#define LOGF(...) ((void)0)
namespace Misses {

// The engine works here, and it has to count as this kind.
inline thread_local const std::function<void(GtWhere::Kind)>* t_work = nullptr;
static void                                                   Work(GtWhere::Kind kind) {
    if (t_work != nullptr) {
        (*t_work)(kind);
    }
}
static bool g_yes = true;
static bool ForkReadOnly() { return false; }
static void ForkGuard(const char*) {}

struct BufferId {
	uint32_t index = 0;
	explicit operator bool() const { return index != 0; }
	bool     operator==(const BufferId&) const = default;
};
constexpr BufferId NULL_BUFFER_ID {};
constexpr uint64_t CACHING_PAGESIZE = 16384;

// --- Buffers (cache/bufferCache.cpp)
struct Common {
	static uint64_t AlignUp(uint64_t value, uint64_t to) { return (value + to - 1u) / to * to; }
	static uint64_t AlignDown(uint64_t value, uint64_t to) { return value / to * to; }
};
struct MemoryUsage {
	enum { DeviceLocal };
};
struct CardMemory {
	enum class Group { Buffers };
};
struct vk {
	struct BufferUsageFlagBits {
		enum { eShaderDeviceAddress = 1 };
	};
};
constexpr int AllFlags = 2;
struct BufferStore {
	struct Buffer {
		uint64_t               address = 0, size = 0;
		[[nodiscard]] uint64_t CpuAddress() const { return address; }
		[[nodiscard]] uint64_t Size() const { return size; }
		[[nodiscard]] int      Handle() const { return 0; }
	};
	using BufferMap = std::map<uint64_t, BufferId>;
	struct OverlapResult {
		BufferMap::iterator first, last;
		uint64_t            begin, end;
		bool                has_stream_leap;
	};
	struct Slots {
		std::map<uint32_t, Buffer> all;
		uint32_t                   next = 0;
		Buffer&                    operator[](BufferId id) { return all.at(id.index); }
		template <class A, class B, class C>
		BufferId insert(A&, B&, C, uint64_t address, int, uint64_t size, bool, CardMemory::Group) {
			all[++next] = {address, size};
			return {next};
		}
	} m_slot_buffers;
	struct Command {
		[[nodiscard]] bool IsInvalid() const { return false; }
	};
	struct Scheduler {
		Command  current;
		Command& Current() { return current; }
	} m_scheduler;
	struct {
		int device = 0;
	} m_graphics;
	BufferMap m_buffers;
	uint64_t  set = 1; // BufferSetGeneration

	[[nodiscard]] bool IsBufferInvalid(BufferId id) const { return !m_slot_buffers.all.contains(id.index); }
	static bool        RangeUsable(uint64_t, uint64_t) { return true; }
	OverlapResult      ResolveOverlaps(uint64_t address, uint64_t size) {
        Work(GtWhere::BufferMake);
        auto begin = address, end = address + size;
        auto first = m_buffers.begin();
        while (first != m_buffers.end() && first->first + m_slot_buffers[first->second].size <= address) {
            ++first;
        }
        auto last = first;
        for (; last != m_buffers.end() && last->first < end; ++last) {
            begin = std::min(begin, last->first);
            end   = std::max(end, last->first + m_slot_buffers[last->second].size);
        }
        return {first, last, begin, end, false};
	}
	void JoinOverlap(BufferId, BufferId old, bool) {
		Work(GtWhere::BufferMake);
		DeleteBuffer(old);
	}
	void Register(BufferId id) {
		m_buffers[m_slot_buffers[id].address] = id;
		set++;
		Work(GtWhere::BufferMake);
	}
	void NoteReleasedOverlap(uint64_t, uint64_t, bool) {}
	void DeleteBuffer(BufferId id);
	BufferId CreateBuffer(uint64_t vaddr, uint64_t size);

	// What FindBuffers asks.
	[[nodiscard]] uint64_t BufferSetGeneration() const { return set; }
	[[nodiscard]] bool     IsBufferAlive(BufferId id, uint64_t address, uint64_t size) const {
        const auto it = m_slot_buffers.all.find(id.index);
        return it != m_slot_buffers.all.end() && it->second.address <= address && address + size <= it->second.address + it->second.size;
	}
	BufferId FindBuffer(uint64_t address, uint64_t size) {
		Work(GtWhere::BufferMiss);
		for (const auto& [at, id]: m_buffers) {
			if (IsBufferAlive(id, address, size)) {
				return id;
			}
		}
		const auto id = CreateBuffer(address, size);
		Work(GtWhere::BufferMiss);
		return id;
	}
	BufferId RefindBuffer(BufferId id, uint64_t address, uint64_t size) { return IsBufferAlive(id, address, size) ? (Work(GtWhere::BufferMiss), id) : FindBuffer(address, size); }
};
using BufferCache = BufferStore;
struct AllocationCounters {
	std::atomic<uint64_t> game_buffers_created {0};
};
static AllocationCounters g_allocation_counters;
template <class... T>
static void SetVulkanObjectNameF(T&&...) {}
#define GT_MISSES_STORE
#include "gt_misses_cut.inc"
#undef GT_MISSES_STORE

// --- The look-up of a shader's buffer (pipeline/descriptors.cpp, FindBuffers)
struct Libs {
	struct LibKernel {
		struct Memory { // Nothing is mapped below 0x10000.
			static uint64_t MappedRangeSize(uint64_t address, uint64_t size) {
				Work(GtWhere::BufferRange);
				return address < 0x10000 ? 0 : size;
			}
			static uint64_t ClampRangeSize(uint64_t, uint64_t size) {
				Work(GtWhere::BufferRange);
				return size;
			}
		};
	};
};
struct BufferTable {
	struct CrossBufferCacheEntry {
		uint64_t address = 0, requested_size = 0, clamped_size = 0;
		BufferId id;
		uint64_t map_generation = 0, buffer_set = 0, image_set = 0, cpu_dirty_gen = 0, lru_gc_tick = 0;
		bool     rebind_valid = false, formatted_ok = false;
	};
	static constexpr size_t            CrossBufferCacheV2Sets = 8192, CrossBufferCacheSize = 1024;
	std::vector<CrossBufferCacheEntry> m_cross_buffer_cache_v2 = std::vector<CrossBufferCacheEntry>(CrossBufferCacheV2Sets * 2u);
	std::vector<CrossBufferCacheEntry> m_cross_buffer_cache    = std::vector<CrossBufferCacheEntry>(CrossBufferCacheSize);
	std::vector<uint8_t>               m_cross_v2_lru          = std::vector<uint8_t>(CrossBufferCacheV2Sets);
	uint64_t                           map_generation          = 1;
	BufferStore                        cache;

	static size_t SetOf(uint64_t address, uint64_t size);
	void          Find(uint64_t address, uint64_t size); // One buffer that a shader names.
};
#define GT_MISSES_FIND
#include "gt_misses_cut.inc"
#undef GT_MISSES_FIND

// What binds it afterwards (RebindBuffers), with a copy that it starts.
static void Bind(bool written, bool empty_entry) {
	const SlowBindPlace place(written, empty_entry);
	Work(written ? GtWhere::BufferWritten : empty_entry ? GtWhere::BufferSlow : GtWhere::Buffers);
	const GtWhere::BufferPart copy(GtWhere::Buffers);
	Work(GtWhere::Buffers);
}
static void BindVertex() {
	VertexRangeMissed([] { Work(GtWhere::BufferVertex); });
	Work(GtWhere::Buffers);
	IndexRangeMissed([] { Work(GtWhere::BufferVertex); });
	Work(GtWhere::Buffers);
}

// --- Targets (renderDraw.cpp and colorRenderTarget.cpp)
constexpr size_t RENDER_COLOR_ATTACHMENTS_MAX = 8;
namespace HW {
struct RenderTarget {
	struct {
		uint64_t addr = 0;
	} base;
	uint32_t info = 0; // All else.
	bool     operator==(const RenderTarget& other) const { return base.addr == other.base.addr && info == other.info; }
};
} // namespace HW
struct ImageId {
	uint32_t index = 0;
	explicit operator bool() const { return index != 0; }
	bool     operator==(const ImageId&) const = default;
};
struct Range {
	uint64_t address = 0, size = 0;
};
struct Description {
	struct {
		Range data;
	} info;
};
struct TextureCache {
	struct TargetState {
		uint64_t image_set = 1, tick = 1, gc_tick = 1;
		bool     operator==(const TargetState&) const = default;
	};
	TargetState                  state;
	std::map<uint64_t, uint64_t> generations; // Of the pictures at an address; 1 where none is written down.
	bool                         clear_waits = false, repeats = true, overlap = false;
	uint32_t                     found = 0;

	static bool               OverlapTargetsEnabled() { return g_yes; }
	[[nodiscard]] TargetState CurrentTargetState() const { return state; }
	[[nodiscard]] bool        IsColorClearCurrent(ImageId, const Description&, uint32_t) const { return !clear_waits; }
	[[nodiscard]] uint64_t    RangeGeneration(Range range) const {
        const auto it = generations.find(range.address);
        return it != generations.end() ? it->second : 1;
	}
	[[nodiscard]] bool RefindImage(ImageId, uint64_t generation, const Description& desc, uint32_t) const { return generation != 0 && generation == RangeGeneration(desc.info.data); }
	ImageId            FindImage(const Description& desc, uint64_t* generation) {
        found++;
        *generation = repeats ? RangeGeneration(desc.info.data) : 0;
        return {static_cast<uint32_t>(desc.info.data.address)};
	}
	[[nodiscard]] bool LastFindOverlap() const { return overlap; }
	void               VerifyOverlapRefind(ImageId, const Description&, bool) {}
	void               PictureComes(uint64_t address) { // Or goes.
        generations[address] = ++state.image_set;
	}
};
struct RenderColorInfo {
	ImageId     image_id;
	Description desc;
	uint32_t    target_slot = 0;
	int         export_mapping = 0;
};
using RenderDepthInfo = RenderColorInfo;
struct DrawRenderState {
	std::array<RenderColorInfo, RENDER_COLOR_ATTACHMENTS_MAX> color_info {};
	uint32_t                                                  color_count = 0, color_constructed = 0;
	RenderDepthInfo                                           depth_info;
};
struct Registers {
	std::array<HW::RenderTarget, RENDER_COLOR_ATTACHMENTS_MAX> targets {};
	uint32_t                                                   mask = 0xffffffff;
	uint64_t                                                   hash = 0; // ContentHash
	[[nodiscard]] const HW::RenderTarget&                      GetRenderTarget(uint32_t slot) const { return targets[slot]; }
	[[nodiscard]] uint32_t                                     GetRenderTargetMask() const { return mask; }
};
struct Commands {
	Registers                      registers;
	[[nodiscard]] const Registers& GetRegisters() const { return registers; }
};
static uint32_t render_target_mask_slot(uint32_t mask, uint32_t slot) { return (mask >> (slot * 4u)) & 15u; }
static bool     graphics_debug_dump_enabled() { return false; }
static bool     g_chain_on = true;
static bool     DrawChainEnabled() { return g_chain_on; }
static bool     ChainStatsEnabled() { return false; }
static void     NoteChainOutcome(uint32_t) {}
static uint64_t g_writes = 0; // Of context registers, the same values again included.
static uint64_t ActiveCxWrites() { return g_writes; }
static bool     ContextUnchanged(uint64_t writes, uint64_t hash, uint64_t now) { return writes == g_writes || hash == now; }
struct RenderExecutor {
	struct ColorTargetSource {
		HW::RenderTarget registers;
		uint32_t         mask = 0, slice_offset = 0;
		bool             ignore_target_mask = false, exact_format = false;
		uint64_t         generation          = 0;
		bool             overlap             = false;
		uint32_t         metadata_base_layer = 0;
		RenderColorInfo  target;
	};
	struct DepthTargetSource {
		uint64_t generation = 0;
		bool     overlap    = false;
		ImageId  image_id;
		uint32_t metadata_base_layer = 0;
	};
	struct DrawChain {
		bool                                                      valid = false;
		uint64_t                                                  cx_writes = 0, cx_hash = 0;
		uint32_t                                                  slice_offset = 0, color_filter = ~0u, mrt_mask = 0;
		TextureCache::TargetState                                 targets {};
		uint32_t                                                  color_count = 0;
		std::array<RenderColorInfo, RENDER_COLOR_ATTACHMENTS_MAX> colors {};
		std::array<uint32_t, RENDER_COLOR_ATTACHMENTS_MAX>        color_base_layers {};
		RenderDepthInfo                                           depth {};
		uint32_t                                                  depth_base_layer   = 0;
		bool                                                      render_state_valid = false;
	};
	struct Context {
		TextureCache  textures;
		TextureCache& GetTextureCache() { return textures; }
	} m_context;
	std::array<ColorTargetSource, RENDER_COLOR_ATTACHMENTS_MAX> m_color_target_sources;
	DepthTargetSource                                           m_depth_target_source;
	DrawChain                                                   m_draw_chain;
	uint32_t                                                    m_color_slot_filter = ~0u;
	static bool                                                 TargetReuseEnabled() { return true; }
	void                                                        BindRenderTarget(ImageId) {}
	bool TakeDrawChain(uint32_t slice_offset, uint32_t mrt_mask, uint64_t cx_hash, DrawRenderState& state);
	void RecordDrawChain(uint32_t slice_offset, uint32_t mrt_mask, uint64_t cx_hash, const DrawRenderState& state);
	void ResolveRenderColorTarget(const Commands& buffer, RenderColorInfo& r, uint32_t render_target_slice_offset, uint32_t rt_slot, bool ignore_target_mask, bool exact_format);

	// PrepareDrawRenderState's way to an indexed draw's targets. True: those of the draw before.
	bool Draw(const Commands& buffer, uint32_t slots, uint32_t slice = 0) {
		DrawRenderState state;
		const auto      hash = buffer.registers.hash;
		if (TakeDrawChain(slice, slots, hash, state)) {
			return true;
		}
		for (uint32_t slot = 0; slot < RENDER_COLOR_ATTACHMENTS_MAX; slot++) {
			if ((slots & (1u << slot)) != 0) {
				ResolveRenderColorTarget(buffer, state.color_info[state.color_count], slice, slot, false, false);
				state.color_count += state.color_info[state.color_count].image_id ? 1u : 0u;
			}
		}
		RecordDrawChain(slice, slots, hash, state);
		return false;
	}
};
#define GT_MISSES_TARGETS
#include "gt_misses_cut.inc"
#undef GT_MISSES_TARGETS

} // namespace Misses
