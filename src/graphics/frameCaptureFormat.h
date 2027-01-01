// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_FRAMECAPTUREFORMAT_H_
#define EMULATOR_SRC_GRAPHICS_FRAMECAPTUREFORMAT_H_

#include <cstdint>

// On-disk format of KYTY_FRAME_CAPTURE (cloud-25, see frameCapture.h). Files in the capture folder:
//   manifest.bin  CaptureManifestHeader, then range_count MemoryRangeDesc, then
//                 video_out_set_count VideoOutBufferSetDesc
//   pages.dat     unique 4 KiB pages, back to back
//   pages.idx     one PageIndexEntry per page of pages.dat
//   snapshot.bin  SnapshotPageRef per non-zero page of GPU-visible memory at the start
//   events.bin    EventHeader + payload, in one total order across threads
//   eop.bin       EopRecord per command-processor label/EOP write (the determinism reference)
// Nothing in it depends on the host GPU vendor: guest addresses, guest pages and guest values only.
namespace Libs::Graphics::ReplayFormat {

inline constexpr char     kMagic[8]        = {'K', 'Y', 'T', 'Y', 'F', 'C', '2', '5'};
inline constexpr uint32_t kFormatVersion   = 2;
inline constexpr uint32_t kPageSize        = 4096;
inline constexpr uint32_t kZeroPageId      = 0;
inline constexpr uint32_t kMaxVideoBuffers = 16;

struct PageHash {
	uint64_t lo = 0;
	uint64_t hi = 0;
	bool     operator==(const PageHash&) const noexcept = default;
};

struct PageHashHasher {
	size_t operator()(const PageHash& h) const noexcept {
		return static_cast<size_t>(h.lo ^ (h.hi * 0x9e3779b97f4a7c15ull));
	}
};

struct PageIndexEntry {
	uint32_t page_id = 0;
	uint32_t flags   = 0; // reserved (compression)
	uint64_t offset  = 0; // byte offset in pages.dat
	uint64_t hash_lo = 0;
	uint64_t hash_hi = 0;
};

// kernel/memory.cpp VirtualRangeType, same order.
enum class MemoryRangeKind : uint32_t {
	Reserved     = 0,
	PoolReserved = 1,
	Direct       = 2,
	Flexible     = 3,
	Pooled       = 4,
	Stack        = 5,
	Code         = 6,
	Runtime      = 7,
};

struct MemoryRangeDesc {
	uint64_t start       = 0;
	uint64_t size        = 0;
	uint64_t phys_offset = 0;
	int32_t  protection  = 0;
	int32_t  memory_type = 0;
	uint32_t kind        = 0; // MemoryRangeKind
	uint32_t reserved    = 0;
	char     name[32]    = {};
};

struct VideoOutBufferSetDesc {
	int32_t  handle          = 0;
	int32_t  set_index       = 0;
	int32_t  buffer_start    = 0;
	int32_t  buffer_num      = 0;
	int32_t  category        = 0;
	uint32_t tiling_mode     = 0;
	uint32_t aspect_ratio    = 0;
	uint32_t width           = 0;
	uint32_t height          = 0;
	uint32_t pitch_in_pixel  = 0;
	uint64_t option          = 0;
	uint64_t pixel_format    = 0;
	uint64_t dcc_clear_color = 0;
	uint32_t dcc_control     = 0;
	uint32_t reserved        = 0;
	uint64_t data_addrs[kMaxVideoBuffers] = {};
	uint64_t meta_addrs[kMaxVideoBuffers] = {};
};

struct SnapshotPageRef {
	uint64_t vaddr   = 0;
	uint32_t page_id = 0;
	uint32_t flags   = 0;
};

enum class EventType : uint32_t {
	CpuWritePages  = 1, // CpuWritePageEntry[]: page contents as of this point
	SubmitGraphics = 2,
	SubmitCompute  = 3,
	Flip           = 4, // FlipPayload: a frame boundary (a GPU flip packet, or a CPU flip to resubmit)
	GpuReadback    = 5, // GpuReadbackPayload: a guest thread touched GPU-written memory
	MapAdd         = 7, // MapPayload: new GPU-visible memory (its pages follow as CpuWritePages)
	MapRemove      = 8, // MapPayload
};

struct EventHeader {
	uint64_t seq           = 0; // total order across threads
	uint32_t type          = 0; // EventType
	uint32_t payload_bytes = 0;
	// Command-processor label/EOP writes done so far (eop.bin entries): how far the GPU had got
	// when this event happened. A replay waits for the same count before applying the event, so
	// guest writes never overtake GPU work the game had waited for.
	uint64_t gpu_progress = 0;
};

struct CpuWritePageEntry {
	uint64_t vaddr   = 0;
	uint32_t page_id = 0;
	uint32_t flags   = 0;
};

struct SubmitGraphicsPayload {
	uint64_t draw_addr  = 0;
	uint32_t draw_dw    = 0;
	uint32_t const_dw   = 0;
	uint64_t const_addr = 0;
};

struct SubmitComputePayload {
	uint32_t queue_id = 0;
	uint32_t cmd_dw   = 0;
	uint64_t cmd_addr = 0;
};

enum class FlipSource : uint32_t { GpuPacket = 0, Cpu = 1 };

struct FlipPayload {
	int32_t  handle      = 0; // CPU flips only
	int32_t  index       = 0;
	int32_t  flip_mode   = 0;
	uint32_t frame_index = 0;
	int64_t  flip_arg    = 0;
	uint32_t source      = 0; // FlipSource
	uint32_t reserved    = 0;
};

struct GpuReadbackPayload {
	uint64_t vaddr    = 0;
	uint64_t size     = 0;
	uint32_t is_write = 0;
	uint32_t reserved = 0;
};

struct MapPayload {
	uint64_t start = 0;
	uint64_t size  = 0;
};

struct EopRecord {
	uint64_t address = 0;
	uint64_t size    = 0;
	uint64_t value   = 0;
};

struct CaptureManifestHeader {
	char     magic[8]              = {'K', 'Y', 'T', 'Y', 'F', 'C', '2', '5'};
	uint32_t version               = kFormatVersion;
	uint32_t page_size             = kPageSize;
	uint32_t frame_count           = 0;
	uint32_t range_count           = 0;
	uint32_t video_out_set_count   = 0;
	uint32_t unique_page_count     = 0;
	uint64_t zero_pages_skipped    = 0;
	uint64_t event_count           = 0;
	uint64_t eop_count             = 0;
	uint64_t watched_bytes         = 0;
	uint64_t total_disk_bytes      = 0;
	uint64_t snapshot_ns           = 0;
	uint64_t total_capture_cost_ns = 0;
};

} // namespace Libs::Graphics::ReplayFormat

#endif // EMULATOR_SRC_GRAPHICS_FRAMECAPTUREFORMAT_H_
