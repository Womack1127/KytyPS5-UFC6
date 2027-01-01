// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/frameReplay.h"

#include "common/file.h"
#include "common/hostException.h"
#include "common/singleton.h"
#include "common/stringUtils.h"
#include "common/switches.h"
#include "graphics/frameCapture.h"
#include "graphics/frameCaptureFormat.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/gpuZones.h"
#include "graphics/host_gpu/renderer/pipeline/shaderPrecompile.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/presentation/videoOut.h"
#include "graphics/shader/shader.h"
#include "kernel/fileSystem.h"
#include "kernel/memory.h"
#include "libs/errno.h"
#include "loader/runtimeLinker.h"
#include "loader/systemContent.h"

#include <SDL3/SDL_events.h>
#include <xxhash.h>

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <span>
#include <string>
#include <thread>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Libs::VideoOut {
bool RestoreBufferSetsForReplay(std::span<const Graphics::ReplayFormat::VideoOutBufferSetDesc> sets);
} // namespace Libs::VideoOut

namespace Libs::Graphics::FrameReplay {

std::atomic<bool> g_active {false};

namespace {

using namespace ReplayFormat;

constexpr int32_t  kGpuProt        = 0x10 | 0x20; // PROT_GPU_READ | PROT_GPU_WRITE
constexpr int32_t  kCpuGpuRwProt   = 0x01 | 0x02 | 0x10 | 0x20;
constexpr int      kGuestMapFixed  = 0x10;
constexpr uint64_t kGuestPageSize  = 0x4000;

std::atomic<RenderContext*> g_context {nullptr};
std::atomic<uint64_t>       g_gpu_progress {0};
std::atomic<int64_t>        g_eop_offset {0};
std::atomic<uint64_t>       g_eop_matched {0};
std::atomic<uint64_t>       g_eop_mismatched {0};
std::atomic<uint64_t>       g_first_drift {UINT64_MAX};
std::atomic<bool>           g_gpu_waiting {false};
std::array<std::atomic<uint64_t>, 256> g_blocked_waits {};
std::vector<EopRecord>      g_expected_eops;
// Per address, the capture's writes to it in order and how many the replay has made: queues interleave
// their writes differently every run, so only the order at one address is comparable.
struct EopSequence {
	std::vector<uint32_t> records;
	size_t                next = 0;
};
std::mutex                                g_eop_seq_mutex;
std::unordered_map<uint64_t, EopSequence> g_eop_by_address;

std::atomic<uint64_t> g_diag_seq {0};
std::atomic<uint32_t> g_diag_type {0};
std::atomic<uint32_t> g_diag_phase {0};
std::atomic<uint32_t> g_diag_frames {0};
std::atomic<uint64_t> g_diag_target_eop {0};
std::atomic<uint64_t> g_diag_payload {0};
std::atomic<bool>     g_diag_running {false};

uint64_t NowNs() noexcept {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
	                                 std::chrono::steady_clock::now().time_since_epoch())
	                                 .count());
}

void RequestWindowQuit() noexcept {
	SDL_Event quit {};
	quit.type = SDL_EVENT_QUIT;
	SDL_PushEvent(&quit);
}

bool ReplayExceptionHandler(const Common::HostException::ExceptionInfo& info) {
	if (info.type != Common::HostException::ExceptionType::AccessViolation) {
		return false;
	}
	using CoreAccess = Common::HostException::AccessViolationType;
	PageFaultAccess access;
	switch (info.access_violation_type) {
		case CoreAccess::Read: access = PageFaultAccess::Read; break;
		case CoreAccess::Write: access = PageFaultAccess::Write; break;
		case CoreAccess::Execute: access = PageFaultAccess::Execute; break;
		default: return false;
	}
	if (access == PageFaultAccess::Execute) {
		(void)LibKernel::Memory::HandleGpuFault(PageFaultAccess::Read, info.access_violation_vaddr);
		return Common::VirtualMemory::RestoreExecute(info.access_violation_vaddr);
	}
	return LibKernel::Memory::HandleGpuFault(access, info.access_violation_vaddr);
}

// Read-only view over pages.dat (memory-mapped on Windows, file fallback otherwise).
class PageStore final {
public:
	~PageStore() { Close(); }

	bool Open(const std::filesystem::path& path) {
		Close();
#if defined(_WIN32)
		m_file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
		                     FILE_ATTRIBUTE_NORMAL, nullptr);
		if (m_file != INVALID_HANDLE_VALUE) {
			LARGE_INTEGER sz {};
			if (GetFileSizeEx(m_file, &sz) && sz.QuadPart > 0) {
				m_size = static_cast<uint64_t>(sz.QuadPart);
				m_map  = CreateFileMappingW(m_file, nullptr, PAGE_READONLY, 0, 0, nullptr);
				if (m_map != nullptr) {
					m_view = static_cast<const uint8_t*>(MapViewOfFile(m_map, FILE_MAP_READ, 0, 0, 0));
					if (m_view != nullptr) {
						return true;
					}
					CloseHandle(m_map);
					m_map = nullptr;
				}
			}
			CloseHandle(m_file);
			m_file = INVALID_HANDLE_VALUE;
		}
#endif
		m_fp = std::fopen(path.string().c_str(), "rb");
		if (m_fp == nullptr) {
			return false;
		}
		std::error_code ec;
		m_size = std::filesystem::file_size(path, ec);
		return !ec;
	}

	void Close() {
#if defined(_WIN32)
		if (m_view != nullptr) {
			UnmapViewOfFile(m_view);
			m_view = nullptr;
		}
		if (m_map != nullptr) {
			CloseHandle(m_map);
			m_map = nullptr;
		}
		if (m_file != INVALID_HANDLE_VALUE) {
			CloseHandle(m_file);
			m_file = INVALID_HANDLE_VALUE;
		}
#endif
		if (m_fp != nullptr) {
			std::fclose(m_fp);
			m_fp = nullptr;
		}
		m_size = 0;
	}

	void PrefetchOffsets(const std::vector<uint64_t>& offsets) const {
#if defined(_WIN32)
		if (m_view == nullptr || offsets.empty()) {
			return;
		}
		std::vector<WIN32_MEMORY_RANGE_ENTRY> ranges;
		ranges.reserve(offsets.size());
		for (const uint64_t off: offsets) {
			if (off + kPageSize <= m_size) {
				ranges.push_back({const_cast<uint8_t*>(m_view + off), kPageSize});
			}
		}
		if (!ranges.empty()) {
			(void)PrefetchVirtualMemory(GetCurrentProcess(), ranges.size(), ranges.data(), 0);
		}
#else
		(void)offsets;
#endif
	}

	[[nodiscard]] const uint8_t* GetPage(uint64_t offset, uint8_t* scratch) const {
		if (offset + kPageSize > m_size) {
			return nullptr;
		}
		if (m_view != nullptr) {
			return m_view + offset;
		}
		if (m_fp == nullptr) {
			return nullptr;
		}
#if defined(_WIN32)
		if (_fseeki64(m_fp, static_cast<long long>(offset), SEEK_SET) != 0) {
			return nullptr;
		}
#else
		if (fseeko(m_fp, static_cast<off_t>(offset), SEEK_SET) != 0) {
			return nullptr;
		}
#endif
		if (std::fread(scratch, 1, kPageSize, m_fp) != kPageSize) {
			return nullptr;
		}
		return scratch;
	}

	[[nodiscard]] bool IsMapped() const noexcept { return m_view != nullptr; }

private:
#if defined(_WIN32)
	HANDLE m_file = INVALID_HANDLE_VALUE;
	HANDLE m_map  = nullptr;
#endif
	const uint8_t* m_view = nullptr;
	std::FILE*     m_fp   = nullptr;
	uint64_t       m_size = 0;
};

template <typename T>
bool ReadFileVector(const std::filesystem::path& path, std::vector<T>& out) {
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in) {
		return false;
	}
	const auto sz = static_cast<size_t>(in.tellg());
	if (sz % sizeof(T) != 0) {
		return false;
	}
	in.seekg(0, std::ios::beg);
	out.resize(sz / sizeof(T));
	if (sz != 0) {
		in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(sz));
	}
	return static_cast<bool>(in);
}

// Wait while Thread_Gpu is actively making progress toward `target`.
// Only returns early when Thread_Gpu explicitly reports it is idle or all pending queues are
// blocked on WAIT_REG_MEM (g_gpu_waiting == true), which resolves capture-time timestamp inversions
// in <0.1 ms without ever cutting off busy GPU/pipeline work or corrupting in-flight memory.
bool WaitForGpuProgress(uint64_t target, uint64_t& stalls) {
	static const bool fast_wait = [] {
		const char* text = KYTY_GETENV("KYTY_REPLAY_FAST_WAIT");
		const bool  on   = text != nullptr && text[0] == '1';
		if (on) {
			std::printf("frame-replay: fast-wait ON (KYTY_REPLAY_FAST_WAIT=1)\n");
			std::fflush(stdout);
		}
		return on;
	}();
	const auto current = [&]() -> uint64_t {
		const int64_t v = static_cast<int64_t>(g_gpu_progress.load(std::memory_order_acquire)) +
		                  g_eop_offset.load(std::memory_order_acquire);
		return v > 0 ? static_cast<uint64_t>(v) : 0u;
	};
	if (current() >= target) {
		return true;
	}
	uint32_t spins = 0;
	while (current() < target) {
		if (g_gpu_waiting.load(std::memory_order_acquire)) {
			// Re-check progress after observing waiting so a final EOP right before idle isn't missed.
			if (current() >= target) {
				return true;
			}
			stalls++;
			return false;
		}
		if (fast_wait || spins < 256) {
			spins++;
			std::this_thread::yield();
		} else {
			std::this_thread::sleep_for(std::chrono::microseconds(50));
		}
	}
	return true;
}

double Percentile(std::vector<double>& sorted, double p) {
	if (sorted.empty()) {
		return 0.0;
	}
	const double idx = p * static_cast<double>(sorted.size() - 1);
	const size_t lo  = static_cast<size_t>(std::floor(idx));
	const size_t hi  = std::min(lo + 1, sorted.size() - 1);
	const double t   = idx - static_cast<double>(lo);
	return sorted[lo] * (1.0 - t) + sorted[hi] * t;
}

Prospero::ShaderBinaryType BinaryTypeFromStage(ShaderType stage) noexcept {
	switch (stage) {
		case ShaderType::Compute: return Prospero::ShaderBinaryType::kCs;
		case ShaderType::Pixel: return Prospero::ShaderBinaryType::kPs;
		case ShaderType::Fetch: return Prospero::ShaderBinaryType::kFs;
		case ShaderType::Local:
		case ShaderType::TessellationControl: return Prospero::ShaderBinaryType::kHs;
		case ShaderType::TessellationEvaluation: return Prospero::ShaderBinaryType::kHsBack;
		case ShaderType::Vertex:
		case ShaderType::Mesh:
		default: return Prospero::ShaderBinaryType::kGs;
	}
}

uint32_t TryScanAgcHeadersInRange(RenderContext* ctx, uint64_t range_start, uint64_t range_size,
                                  std::unordered_set<uint64_t>& registered) {
	if (range_size < sizeof(Shader)) {
		return 0;
	}
	uint32_t       added = 0;
	const uint8_t* base  = reinterpret_cast<const uint8_t*>(range_start);
	const uint64_t limit = range_size - sizeof(Shader);
	for (uint64_t off = 0; off <= limit; off += 4u) {
		uint32_t magic[2];
		std::memcpy(magic, base + off, sizeof(magic));
		if (magic[0] != 0x34333231u || magic[1] != 0x00000018u) {
			continue;
		}
		Shader h {};
		std::memcpy(&h, base + off, sizeof(h));
		const uint64_t code_va = reinterpret_cast<uint64_t>(h.code);
		if (code_va == 0 || (code_va & 0xFFFF0000000000FFull) != 0 || h.shader_size == 0 ||
		    (h.shader_size % 4u) != 0 || h.shader_size > 0x400000u || h.type > 8u) {
			continue;
		}
		if (!ctx->IsMapped(code_va, h.shader_size)) {
			continue;
		}
		const uint64_t ud_va   = reinterpret_cast<uint64_t>(h.user_data);
		const uint64_t isem_va = reinterpret_cast<uint64_t>(h.input_semantics);
		if ((ud_va != 0 && !ctx->IsMapped(ud_va, sizeof(ShaderUserData))) ||
		    (isem_va != 0 && h.num_input_semantics > 0 &&
		     !ctx->IsMapped(isem_va, h.num_input_semantics * sizeof(ShaderSemantic)))) {
			continue;
		}
		ShaderMappedData map {};
		map.type                = static_cast<Prospero::ShaderBinaryType>(h.type);
		map.user_data           = h.user_data;
		map.input_semantics     = h.input_semantics;
		map.num_input_semantics = h.num_input_semantics;
		map.code_size_bytes     = h.shader_size;
		map.scratch_size_dwords = h.scratch_size_dw_per_thread;
		ShaderMapUserData(code_va, map);
		if (registered.insert(code_va).second) {
			added++;
		}
	}
	return added;
}

uint32_t MatchJournalShadersInPages(RenderContext* ctx, const std::vector<SnapshotPageRef>& snap_refs,
                                    std::unordered_set<uint64_t>& registered) {
	std::string title_id;
	if (!Loader::SystemContentParamSfoGetString("TITLE_ID", &title_id) || title_id.empty()) {
		return 0;
	}
	const std::filesystem::path journal_path =
	    std::filesystem::path("_PipelineCache") / (title_id + ".shaders");
	std::error_code ec;
	if (!std::filesystem::is_regular_file(journal_path, ec)) {
		return 0;
	}
	const auto records = ShaderPrecompile::ReadJournal(journal_path);
	struct JShader {
		Prospero::ShaderBinaryType type                = Prospero::ShaderBinaryType::kCs;
		uint32_t                   scratch_size_dwords = 0;
		std::vector<uint32_t>      code;
	};
	std::unordered_multimap<uint64_t, JShader> by_prefix;
	std::unordered_set<uint64_t>               seen_blobs;
	auto add_blob = [&](const std::vector<uint32_t>& words, Prospero::ShaderBinaryType type,
	                    uint32_t scratch) {
		if (words.size() < 2u) {
			return;
		}
		const uint64_t key = static_cast<uint64_t>(words[0]) | (static_cast<uint64_t>(words[1]) << 32u);
		const uint64_t sig = XXH3_64bits(words.data(), words.size() * sizeof(uint32_t)) ^
		                     (static_cast<uint64_t>(type) << 56u);
		if (!seen_blobs.insert(sig).second) {
			return;
		}
		by_prefix.emplace(key, JShader {type, scratch, words});
	};
	for (const auto& rec: records) {
		uint32_t scratch = 0;
		if (const auto* cs = std::get_if<ShaderComputeInputInfo>(&rec.info)) {
			scratch = cs->scratch_size_dwords;
		} else if (const auto* ps = std::get_if<ShaderPixelInputInfo>(&rec.info)) {
			scratch = ps->scratch_size_dwords;
		} else if (const auto* vs = std::get_if<ShaderVertexInputInfo>(&rec.info)) {
			scratch = vs->scratch_size_dwords;
		}
		add_blob(rec.code, BinaryTypeFromStage(rec.stage), scratch);
		if (!rec.back_code.empty()) {
			add_blob(rec.back_code, Prospero::ShaderBinaryType::kGsBack, scratch);
		}
	}
	if (by_prefix.empty()) {
		return 0;
	}

	uint32_t added = 0;
	for (const auto& ref: snap_refs) {
		if (ref.page_id == kZeroPageId) {
			continue;
		}
		const uint64_t page_va = ref.vaddr;
		for (uint64_t sub = 0; sub < kPageSize; sub += 256u) {
			const uint64_t addr = page_va + sub;
			if (registered.contains(addr)) {
				continue;
			}
			uint64_t prefix = 0;
			std::memcpy(&prefix, reinterpret_cast<const void*>(addr), sizeof(prefix));
			const auto [first, last] = by_prefix.equal_range(prefix);
			for (auto it = first; it != last; ++it) {
				const auto&    js    = it->second;
				const uint64_t bytes = static_cast<uint64_t>(js.code.size()) * sizeof(uint32_t);
				if (!ctx->IsMapped(addr, bytes)) {
					continue;
				}
				if (std::memcmp(reinterpret_cast<const void*>(addr), js.code.data(), bytes) == 0) {
					ShaderMappedData map {};
					map.type                = js.type;
					map.code_size_bytes     = static_cast<uint32_t>(bytes);
					map.scratch_size_dwords = js.scratch_size_dwords;
					ShaderMapUserData(addr, map);
					registered.insert(addr);
					added++;
					break;
				}
			}
		}
	}
	return added;
}

} // namespace

void Install(RenderContext* context) noexcept {
	g_context.store(context, std::memory_order_release);
}

void NoteBlockedWait(uint32_t queue, uint64_t address) noexcept {
	g_blocked_waits[queue % g_blocked_waits.size()].store(address, std::memory_order_release);
}

void SetGpuWaiting(bool waiting) noexcept {
	g_gpu_waiting.store(waiting, std::memory_order_release);
}

uint64_t CapturedTimestamp(uint64_t address, uint64_t size, uint64_t live) noexcept {
	std::scoped_lock lock(g_eop_seq_mutex);
	if (const auto it = g_eop_by_address.find(address); it != g_eop_by_address.end()) {
		const auto& seq = it->second;
		if (seq.next < seq.records.size() && g_expected_eops[seq.records[seq.next]].size == size) {
			return g_expected_eops[seq.records[seq.next]].value;
		}
	}
	return live;
}

void NoteEopWrite(uint64_t address, uint64_t size, uint64_t value) noexcept {
	g_gpu_progress.fetch_add(1, std::memory_order_acq_rel);
	std::scoped_lock lock(g_eop_seq_mutex);
	const EopRecord* exp   = nullptr;
	uint32_t         index = UINT32_MAX;
	if (const auto it = g_eop_by_address.find(address); it != g_eop_by_address.end()) {
		auto& seq = it->second;
		if (seq.next < seq.records.size()) {
			index = seq.records[seq.next++];
			exp   = &g_expected_eops[index];
		}
	}
	if (exp != nullptr && exp->size == size && exp->value == value) {
		g_eop_matched.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	// The first mismatches (an address the capture never wrote that often, or another value).
	if (g_eop_mismatched.fetch_add(1, std::memory_order_relaxed) < 24) {
		std::printf("frame-replay: eop write 0x%" PRIx64 "/%" PRIu64 "=0x%" PRIx64 ", capture #%" PRId64
		            " there: 0x%" PRIx64 "/%" PRIu64 "\n",
		            address, size, value, exp != nullptr ? static_cast<int64_t>(index) : -1,
		            exp != nullptr ? exp->value : 0, exp != nullptr ? exp->size : 0);
	}
	uint64_t expected_none = UINT64_MAX;
	g_first_drift.compare_exchange_strong(expected_none, index, std::memory_order_relaxed);
}

void Run(const std::filesystem::path& dir, uint32_t max_frames, uint32_t warmup_frames) {
	const uint64_t boot_start = NowNs();
	auto*          ctx        = g_context.load(std::memory_order_acquire);
	if (ctx == nullptr) {
		std::printf("frame-replay: RenderContext not installed\n");
		std::fflush(stdout);
		RequestWindowQuit();
		return;
	}

	if (!Common::HostException::InstallHandler(ReplayExceptionHandler)) {
		std::printf("frame-replay: warning: failed to install exception handler\n");
		std::fflush(stdout);
	}

	// 1. Load manifest.bin
	CaptureManifestHeader              header {};
	std::vector<MemoryRangeDesc>       ranges;
	std::vector<VideoOutBufferSetDesc> video_sets;
	{
		std::ifstream in(dir / "manifest.bin", std::ios::binary);
		if (!in) {
			std::printf("frame-replay: cannot open %s\n", (dir / "manifest.bin").string().c_str());
			std::fflush(stdout);
			RequestWindowQuit();
			return;
		}
		in.read(reinterpret_cast<char*>(&header), sizeof(header));
		if (!in || std::memcmp(header.magic, kMagic, sizeof(kMagic)) != 0 ||
		    header.version != kFormatVersion || header.page_size != kPageSize) {
			std::printf("frame-replay: invalid manifest header (ver=%u page=%u)\n", header.version,
			            header.page_size);
			std::fflush(stdout);
			RequestWindowQuit();
			return;
		}
		ranges.resize(header.range_count);
		video_sets.resize(header.video_out_set_count);
		if (!ranges.empty()) {
			in.read(reinterpret_cast<char*>(ranges.data()),
			        static_cast<std::streamsize>(ranges.size() * sizeof(MemoryRangeDesc)));
		}
		if (!video_sets.empty()) {
			in.read(reinterpret_cast<char*>(video_sets.data()),
			        static_cast<std::streamsize>(video_sets.size() * sizeof(VideoOutBufferSetDesc)));
		}
		if (!in) {
			std::printf("frame-replay: truncated manifest.bin\n");
			std::fflush(stdout);
			RequestWindowQuit();
			return;
		}
	}

	// 2. Load pages.idx, snapshot.bin, events.bin, eop.bin, and mmap pages.dat
	std::vector<PageIndexEntry>  page_index;
	std::vector<SnapshotPageRef> snapshot_refs;
	std::vector<uint8_t>         events_buf;
	PageStore                    page_store;
	if (!ReadFileVector(dir / "pages.idx", page_index) ||
	    !ReadFileVector(dir / "snapshot.bin", snapshot_refs) ||
	    !ReadFileVector(dir / "events.bin", events_buf) ||
	    !ReadFileVector(dir / "eop.bin", g_expected_eops) || !page_store.Open(dir / "pages.dat")) {
		g_expected_eops.clear();
		std::printf("frame-replay: failed to open capture data files in %s\n", dir.string().c_str());
		std::fflush(stdout);
		RequestWindowQuit();
		return;
	}
	for (uint32_t i = 0; i < g_expected_eops.size(); i++) {
		g_eop_by_address[g_expected_eops[i].address].records.push_back(i);
	}

	std::vector<uint64_t> page_offsets(header.unique_page_count + 1u, UINT64_MAX);
	for (const auto& entry: page_index) {
		if (entry.page_id < page_offsets.size()) {
			page_offsets[entry.page_id] = entry.offset;
		}
	}
	page_index.clear();
	page_index.shrink_to_fit();

	const uint32_t target_frames =
	    (max_frames > 0 && max_frames < header.frame_count) ? max_frames : header.frame_count;
	std::printf("frame-replay: loading %s (%u/%u frames, %u ranges, %u unique pages, mmap=%d)\n",
	            dir.string().c_str(), target_frames, header.frame_count, header.range_count,
	            header.unique_page_count, page_store.IsMapped() ? 1 : 0);
	std::fflush(stdout);

	// 3. Restore GPU-visible Direct/Flexible/Pooled memory ranges at their original VAs & phys offsets.
	struct PhysInterval {
		uint64_t start       = 0;
		uint64_t end         = 0;
		int32_t  memory_type = 0;
	};
	std::vector<PhysInterval>     direct_phys;
	std::vector<MemoryRangeDesc>  gpu_direct;
	std::vector<MemoryRangeDesc>  gpu_flex;
	std::vector<MemoryRangeDesc>  gpu_code;
	std::unordered_set<std::string> tried_prx;
	for (const auto& r: ranges) {
		if (r.size == 0) {
			continue;
		}
		const auto kind = static_cast<MemoryRangeKind>(r.kind);
		if (kind == MemoryRangeKind::Code) {
			if (!ctx->IsMapped(r.start, std::min<uint64_t>(r.size, kPageSize)) && r.name[0] != '\0') {
				std::string mod(r.name, strnlen(r.name, sizeof(r.name)));
				if (tried_prx.insert(mod).second) {
					auto* rt = Common::Singleton<Loader::RuntimeLinker>::Instance();
					for (const std::string& cand: {std::string("/app0/") + mod,
					                               std::string("/app0/") + mod + ".prx",
					                               std::string("/app0/sce_module/") + mod,
					                               std::string("/app0/sce_module/") + mod + ".prx"}) {
						const auto real = LibKernel::FileSystem::GetRealCodeFilename(cand);
						if (!real.empty() && Common::File::IsFileExisting(real)) {
							std::printf("frame-replay: loading dynamic module %s\n", cand.c_str());
							std::fflush(stdout);
							(void)rt->LoadProgram(real);
							break;
						}
					}
				}
			}
			if ((r.protection & kGpuProt) != 0 && ctx->IsMapped(r.start, r.size)) {
				gpu_code.push_back(r);
			}
			continue;
		}
		if ((r.protection & kGpuProt) == 0) {
			continue;
		}
		if (kind == MemoryRangeKind::Direct) {
			gpu_direct.push_back(r);
			direct_phys.push_back({r.phys_offset, r.phys_offset + r.size, r.memory_type});
		} else if (kind == MemoryRangeKind::Flexible || kind == MemoryRangeKind::Pooled) {
			gpu_flex.push_back(r);
		}
	}

	std::sort(direct_phys.begin(), direct_phys.end(),
	          [](const PhysInterval& a, const PhysInterval& b) { return a.start < b.start; });
	std::vector<PhysInterval> merged_phys;
	for (const auto& iv: direct_phys) {
		if (!merged_phys.empty() && iv.start <= merged_phys.back().end) {
			merged_phys.back().end = std::max(merged_phys.back().end, iv.end);
		} else {
			merged_phys.push_back(iv);
		}
	}

	uint64_t alloc_fail = 0;
	for (const auto& iv: merged_phys) {
		int64_t   phys_out = 0;
		const int rc       = LibKernel::Memory::KernelAllocateDirectMemory(
		    static_cast<int64_t>(iv.start), static_cast<int64_t>(iv.end),
		    static_cast<size_t>(iv.end - iv.start), kGuestPageSize, iv.memory_type, &phys_out);
		if (rc != OK || static_cast<uint64_t>(phys_out) != iv.start) {
			alloc_fail++;
			if (alloc_fail <= 8) {
				std::printf("frame-replay: warning: alloc direct [0x%" PRIx64 "..0x%" PRIx64
				            ") rc=0x%x out=0x%" PRIx64 "\n",
				            iv.start, iv.end, rc, static_cast<uint64_t>(phys_out));
			}
		}
	}

	uint64_t map_ok   = 0;
	uint64_t map_fail = 0;
	for (const auto& r: gpu_direct) {
		void*     va = reinterpret_cast<void*>(r.start);
		const int rc = LibKernel::Memory::KernelMapDirectMemory2(
		    &va, static_cast<size_t>(r.size), r.memory_type, r.protection, kGuestMapFixed,
		    static_cast<int64_t>(r.phys_offset), kGuestPageSize);
		if (rc == OK) {
			map_ok++;
		} else {
			map_fail++;
			if (map_fail <= 8) {
				std::printf("frame-replay: warning: map direct va=0x%" PRIx64 " sz=0x%" PRIx64
				            " phys=0x%" PRIx64 " rc=0x%x\n",
				            r.start, r.size, r.phys_offset, rc);
			}
		}
	}
	for (const auto& r: gpu_flex) {
		void*     va = reinterpret_cast<void*>(r.start);
		const int rc = LibKernel::Memory::KernelMapFlexibleMemory(&va, static_cast<size_t>(r.size),
		                                                          r.protection, kGuestMapFixed);
		if (rc == OK) {
			map_ok++;
		} else {
			map_fail++;
		}
	}

	// 4. Restore VideoOut display buffer sets
	if (!video_sets.empty() && !Libs::VideoOut::RestoreBufferSetsForReplay(video_sets)) {
		std::printf("frame-replay: warning: RestoreBufferSetsForReplay failed\n");
	}

	// 5. Populate initial memory snapshot
	alignas(64) uint8_t scratch[kPageSize];
	uint64_t            snap_written = 0;
	for (const auto& ref: snapshot_refs) {
		if (ref.page_id == kZeroPageId || ref.page_id >= page_offsets.size() ||
		    page_offsets[ref.page_id] == UINT64_MAX) {
			continue;
		}
		const uint8_t* ptr = page_store.GetPage(page_offsets[ref.page_id], scratch);
		if (ptr != nullptr) {
			LibKernel::Memory::WriteBacking(ref.vaddr, ptr, kPageSize);
			snap_written++;
		}
	}
	// 5b. Rebuild ShaderMap from AGC Shader headers in snapshot memory + .shaders journal fallback
	std::unordered_set<uint64_t> registered_shaders;
	uint32_t                     hdr_shaders = 0;
	for (const auto& r: gpu_direct) {
		hdr_shaders += TryScanAgcHeadersInRange(ctx, r.start, r.size, registered_shaders);
	}
	for (const auto& r: gpu_flex) {
		hdr_shaders += TryScanAgcHeadersInRange(ctx, r.start, r.size, registered_shaders);
	}
	for (const auto& r: gpu_code) {
		hdr_shaders += TryScanAgcHeadersInRange(ctx, r.start, r.size, registered_shaders);
		for (uint64_t pg = r.start; pg < r.start + r.size; pg += kPageSize) {
			snapshot_refs.push_back({pg, 1u, 0u});
		}
	}
	const uint32_t journal_shaders = MatchJournalShadersInPages(ctx, snapshot_refs, registered_shaders);

	snapshot_refs.clear();
	snapshot_refs.shrink_to_fit();

	const double load_ms = static_cast<double>(NowNs() - boot_start) / 1e6;
	std::printf("frame-replay: setup done in %.0f ms (mapped %" PRIu64 " ok / %" PRIu64
	            " fail, direct-alloc-fail=%" PRIu64 ", snapshot %" PRIu64
	            " pages, shaders=%u hdr + %u journal)\n",
	            load_ms, map_ok, map_fail, alloc_fail, snap_written, hdr_shaders, journal_shaders);
	std::fflush(stdout);

	// 6. Activate EOP tracking and replay events.bin
	g_gpu_progress.store(0, std::memory_order_release);
	g_eop_offset.store(0, std::memory_order_release);
	g_eop_matched.store(0, std::memory_order_relaxed);
	g_eop_mismatched.store(0, std::memory_order_relaxed);
	g_first_drift.store(UINT64_MAX, std::memory_order_relaxed);
	g_gpu_waiting.store(false, std::memory_order_release);
	g_active.store(true, std::memory_order_release);

	struct DynMap {
		int64_t  phys = -1;
		uint64_t size = 0;
	};
	std::unordered_map<uint64_t, DynMap> dynamic_maps;
	alignas(64) static const uint8_t     kZeroPage[kPageSize] = {};

	auto&               gpu            = ctx->GetGpu();
	size_t              pos            = 0;
	uint32_t            frames_done    = 0;
	uint64_t            timeouts       = 0;
	uint64_t            events_applied = 0;
	uint64_t            measure_start  = 0;
	uint64_t            last_frame_ns  = NowNs();
	std::vector<double> frame_ms;
	frame_ms.reserve(target_frames);

	g_diag_seq.store(UINT64_MAX, std::memory_order_relaxed);
	g_diag_frames.store(0, std::memory_order_relaxed);
	g_diag_running.store(true, std::memory_order_release);
	std::jthread watchdog([](std::stop_token st) {
		uint64_t last_seq   = UINT64_MAX;
		uint64_t last_eop   = 0;
		uint32_t stuck_hits = 0;
		while (!st.stop_requested() && g_diag_running.load(std::memory_order_acquire)) {
			for (int i = 0; i < 30 && !st.stop_requested() && g_diag_running.load(std::memory_order_acquire); i++) {
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
			}
			if (st.stop_requested() || !g_diag_running.load(std::memory_order_acquire)) {
				break;
			}
			const uint64_t cur_seq = g_diag_seq.load(std::memory_order_relaxed);
			const uint64_t cur_eop = g_gpu_progress.load(std::memory_order_acquire);
			if (cur_seq == last_seq && cur_eop == last_eop) {
				stuck_hits++;
				if (stuck_hits <= 5) {
					std::printf("frame-replay: STALLED %us at seq=%" PRIu64 " type=%u phase=%u "
					            "frames=%u eop=%" PRIu64 "/%" PRIu64 " payload=%" PRIu64 "\n",
					            stuck_hits * 3u, cur_seq,
					            g_diag_type.load(std::memory_order_relaxed),
					            g_diag_phase.load(std::memory_order_relaxed),
					            g_diag_frames.load(std::memory_order_relaxed), cur_eop,
					            g_diag_target_eop.load(std::memory_order_relaxed),
					            g_diag_payload.load(std::memory_order_relaxed));
					std::fflush(stdout);
				}
			} else {
				last_seq   = cur_seq;
				last_eop   = cur_eop;
				stuck_hits = 0;
			}
		}
	});

	static const bool prefetch_on = [] {
		const char* text = KYTY_GETENV("KYTY_REPLAY_PREFETCH");
		const bool  on   = text != nullptr && text[0] == '1';
		if (on) {
			std::printf("frame-replay: pages.dat prefetch ON (KYTY_REPLAY_PREFETCH=1)\n");
			std::fflush(stdout);
		}
		return on;
	}();
	const auto prefetch_next_frame = [&](size_t scan_pos) {
		if (!prefetch_on) {
			return;
		}
		std::vector<uint64_t> offsets;
		offsets.reserve(1024);
		while (scan_pos + sizeof(EventHeader) <= events_buf.size() && offsets.size() < 4096) {
			EventHeader next {};
			std::memcpy(&next, events_buf.data() + scan_pos, sizeof(next));
			scan_pos += sizeof(next);
			if (scan_pos + next.payload_bytes > events_buf.size()) {
				break;
			}
			if (static_cast<EventType>(next.type) == EventType::CpuWritePages) {
				const size_t n = next.payload_bytes / sizeof(CpuWritePageEntry);
				const auto*  e = reinterpret_cast<const CpuWritePageEntry*>(events_buf.data() + scan_pos);
				for (size_t i = 0; i < n && offsets.size() < 4096; i++) {
					if (e[i].page_id != kZeroPageId && e[i].page_id < page_offsets.size() &&
					    page_offsets[e[i].page_id] != UINT64_MAX) {
						offsets.push_back(page_offsets[e[i].page_id]);
					}
				}
			} else if (static_cast<EventType>(next.type) == EventType::Flip) {
				break;
			}
			scan_pos += next.payload_bytes;
		}
		page_store.PrefetchOffsets(offsets);
	};
	prefetch_next_frame(pos);

	while (pos + sizeof(EventHeader) <= events_buf.size() && frames_done < target_frames) {
		EventHeader eh {};
		std::memcpy(&eh, events_buf.data() + pos, sizeof(eh));
		pos += sizeof(eh);
		if (pos + eh.payload_bytes > events_buf.size()) {
			std::printf("frame-replay: truncated event at seq=%" PRIu64 "\n", eh.seq);
			break;
		}
		const uint8_t* payload = events_buf.data() + pos;
		pos += eh.payload_bytes;

		g_diag_seq.store(eh.seq, std::memory_order_relaxed);
		g_diag_type.store(eh.type, std::memory_order_relaxed);
		g_diag_target_eop.store(eh.gpu_progress, std::memory_order_relaxed);
		g_diag_payload.store(eh.payload_bytes, std::memory_order_relaxed);
		g_diag_phase.store(1, std::memory_order_relaxed);

		bool stalled = false; // debug: this event went ahead before the GPU reached its recorded progress
		if (eh.gpu_progress > 0) {
			stalled = !WaitForGpuProgress(eh.gpu_progress, timeouts);
			// The recording stores pages when it finds them written, later than the game wrote them:
			// a GPU wait inside the gap blocks on a page of this very event. Writing the whole event
			// now would change data the GPU still reads (menu recording 20261213: device loss), so
			// only the page waited for goes early.
			std::vector<uint64_t> early;
			while (stalled && static_cast<EventType>(eh.type) == EventType::CpuWritePages) {
				bool wrote = false;
				for (auto& wait: g_blocked_waits) {
					const auto vpage = wait.load(std::memory_order_acquire) & ~uint64_t {kPageSize - 1};
					if (vpage == 0 || std::find(early.begin(), early.end(), vpage) != early.end()) {
						continue;
					}
					early.push_back(vpage);
					for (size_t i = 0; i < eh.payload_bytes / sizeof(CpuWritePageEntry); i++) {
						CpuWritePageEntry e {};
						std::memcpy(&e, payload + i * sizeof(e), sizeof(e));
						if (e.vaddr != vpage) {
							continue;
						}
						const uint8_t* ptr = kZeroPage;
						if (e.page_id != kZeroPageId && e.page_id < page_offsets.size() &&
						    page_offsets[e.page_id] != UINT64_MAX) {
							ptr = page_store.GetPage(page_offsets[e.page_id], scratch);
						}
						if (ptr != nullptr) {
							(void)ctx->InvalidateMemory(vpage, kPageSize);
							LibKernel::Memory::WriteBacking(vpage, ptr, kPageSize);
							wrote = true;
							std::printf("frame-replay: early page seq=%" PRIu64 " 0x%" PRIx64 " eop=%" PRIu64 "\n", eh.seq,
							            vpage, g_gpu_progress.load(std::memory_order_acquire));
						}
						break;
					}
				}
				if (!wrote) {
					for (uint32_t q = 0; q < g_blocked_waits.size(); q++) {
						if (const auto at = g_blocked_waits[q].load(std::memory_order_acquire); at != 0) {
							std::printf("frame-replay: queue %u waits at 0x%" PRIx64 ", not in seq=%" PRIu64 "\n", q, at, eh.seq);
						}
					}
					break;
				}
				gpu.WakeBlockedForReplay();
				stalled = !WaitForGpuProgress(eh.gpu_progress, timeouts);
			}
			if (stalled) {
				std::printf("frame-replay: stall #%" PRIu64 " frame=%u seq=%" PRIu64 " type=%u target_eop=%" PRIu64
				            " eop=%" PRIu64 " payload=%u\n",
				            timeouts, frames_done, eh.seq, uint32_t {eh.type}, eh.gpu_progress,
				            g_gpu_progress.load(std::memory_order_acquire), uint32_t(eh.payload_bytes));
				std::fflush(stdout);
			}
		}
		g_diag_phase.store(2, std::memory_order_relaxed);

		const auto type = static_cast<EventType>(eh.type);
		switch (type) {
			case EventType::CpuWritePages: {
				const size_t count = eh.payload_bytes / sizeof(CpuWritePageEntry);
				if (count == 0) {
					break;
				}
				std::vector<CpuWritePageEntry> entries(count);
				std::memcpy(entries.data(), payload, count * sizeof(CpuWritePageEntry));
				std::sort(entries.begin(), entries.end(),
				          [](const CpuWritePageEntry& a, const CpuWritePageEntry& b) {
					          return a.vaddr < b.vaddr;
				          });
				// Invalidate coalesced runs first so BufferCache/TextureCache never overwrite our bytes.
				g_diag_phase.store(21, std::memory_order_relaxed);
				for (size_t i = 0; i < entries.size();) {
					size_t j = i + 1;
					while (j < entries.size() && entries[j].vaddr == entries[j - 1].vaddr + kPageSize) {
						j++;
					}
					(void)ctx->InvalidateMemory(entries[i].vaddr, (j - i) * kPageSize);
					if (stalled) {
						std::printf("frame-replay: stall write 0x%" PRIx64 " +0x%" PRIx64 "\n",
						            uint64_t {entries[i].vaddr}, uint64_t {(j - i) * kPageSize});
					}
					i = j;
				}
				g_diag_phase.store(22, std::memory_order_relaxed);
				for (const auto& e: entries) {
					const uint8_t* ptr = kZeroPage;
					if (e.page_id != kZeroPageId && e.page_id < page_offsets.size() &&
					    page_offsets[e.page_id] != UINT64_MAX) {
						ptr = page_store.GetPage(page_offsets[e.page_id], scratch);
						if (ptr == nullptr) {
							continue;
						}
					}
					LibKernel::Memory::WriteBacking(e.vaddr, ptr, kPageSize);
				}
				g_diag_phase.store(23, std::memory_order_relaxed);
				for (size_t i = 0; i < entries.size();) {
					size_t j = i + 1;
					while (j < entries.size() && entries[j].vaddr == entries[j - 1].vaddr + kPageSize) {
						j++;
					}
					(void)TryScanAgcHeadersInRange(ctx, entries[i].vaddr, (j - i) * kPageSize,
					                               registered_shaders);
					i = j;
				}
				if (g_gpu_waiting.load(std::memory_order_acquire)) {
					gpu.WakeBlockedForReplay();
				}
				break;
			}
			case EventType::SubmitGraphics: {
				if (eh.payload_bytes < sizeof(SubmitGraphicsPayload)) {
					break;
				}
				SubmitGraphicsPayload p {};
				std::memcpy(&p, payload, sizeof(p));
				const std::span<const uint32_t> draw(reinterpret_cast<const uint32_t*>(p.draw_addr),
				                                     p.draw_dw);
				const std::span<const uint32_t> cbuf(
				    p.const_addr != 0 ? reinterpret_cast<const uint32_t*>(p.const_addr) : nullptr,
				    p.const_dw);
				g_diag_phase.store(31, std::memory_order_relaxed);
				gpu.Submit(draw, cbuf);
				break;
			}
			case EventType::SubmitCompute: {
				if (eh.payload_bytes < sizeof(SubmitComputePayload)) {
					break;
				}
				SubmitComputePayload p {};
				std::memcpy(&p, payload, sizeof(p));
				const std::span<const uint32_t> cmds(reinterpret_cast<const uint32_t*>(p.cmd_addr),
				                                     p.cmd_dw);
				g_diag_phase.store(41, std::memory_order_relaxed);
				gpu.SubmitCompute(p.queue_id, cmds);
				break;
			}
			case EventType::Flip: {
				if (eh.payload_bytes >= sizeof(FlipPayload)) {
					FlipPayload p {};
					std::memcpy(&p, payload, sizeof(p));
					if (static_cast<FlipSource>(p.source) == FlipSource::Cpu) {
						(void)Libs::VideoOut::VideoOutSubmitFlip(p.handle, p.index, p.flip_mode, p.flip_arg);
					}
				}
				const uint64_t now = NowNs();
				frames_done++;
				g_diag_frames.store(frames_done, std::memory_order_relaxed);
				prefetch_next_frame(pos);
				if (const char* at = KYTY_GETENV("KYTY_FRAME_REPLAY_CAPTURE_AT");
				    at != nullptr && std::strtoul(at, nullptr, 10) == frames_done) {
					FrameCapture::ArmFromMenu();
					FrameCapture::NoteFlipPacket();
				}
				if (frames_done == 1 && eh.gpu_progress > 0 &&
				    g_eop_offset.load(std::memory_order_acquire) == 0) {
					const uint64_t raw = g_gpu_progress.load(std::memory_order_acquire);
					if (raw > 0 && raw < eh.gpu_progress) {
						const int64_t off =
						    static_cast<int64_t>(eh.gpu_progress) - static_cast<int64_t>(raw);
						g_eop_offset.store(off, std::memory_order_release);
						g_eop_matched.store(0, std::memory_order_relaxed);
						g_eop_mismatched.store(0, std::memory_order_relaxed);
						g_first_drift.store(UINT64_MAX, std::memory_order_relaxed);
						std::printf("frame-replay: calibrated eop_offset=%+" PRId64 " (raw=%" PRIu64
						            " expected=%" PRIu64 ")\n",
						            off, raw, eh.gpu_progress);
						std::fflush(stdout);
					}
				}
				if (frames_done == warmup_frames) {
					measure_start = now;
					GpuZones::g_cost_map_frames.store(0, std::memory_order_relaxed);
					GpuZones::g_cost_map_measuring.store(true, std::memory_order_release);
				} else if (frames_done > warmup_frames) {
					GpuZones::g_cost_map_frames.fetch_add(1, std::memory_order_relaxed);
					frame_ms.push_back(static_cast<double>(now - last_frame_ns) / 1e6);
				}
				last_frame_ns = now;
				if (frames_done <= 5 || frames_done % 25 == 0 || frames_done == target_frames) {
					std::printf("frame-replay: frame %u/%u (seq=%" PRIu64 ", eop=%" PRIu64
					            ", stalls=%" PRIu64 ", mismatch=%" PRIu64 ")\n",
					            frames_done, target_frames, eh.seq,
					            g_gpu_progress.load(std::memory_order_acquire), timeouts,
					            g_eop_mismatched.load(std::memory_order_relaxed));
					std::fflush(stdout);
				}
				break;
			}
			case EventType::GpuReadback: {
				if (eh.payload_bytes < sizeof(GpuReadbackPayload)) {
					break;
				}
				GpuReadbackPayload p {};
				std::memcpy(&p, payload, sizeof(p));
				g_diag_phase.store(51, std::memory_order_relaxed);
				(void)ctx->HandleFault(p.is_write != 0 ? PageFaultAccess::Write : PageFaultAccess::Read,
				                       p.vaddr);
				break;
			}
			case EventType::MapAdd: {
				if (eh.payload_bytes < sizeof(MapPayload)) {
					break;
				}
				MapPayload p {};
				std::memcpy(&p, payload, sizeof(p));
				g_diag_phase.store(61, std::memory_order_relaxed);
				const uint64_t aligned_sz = (p.size + kGuestPageSize - 1u) & ~(kGuestPageSize - 1u);
				int64_t        phys       = 0;
				void*          va         = reinterpret_cast<void*>(p.start);
				if (LibKernel::Memory::KernelAllocateMainDirectMemory(aligned_sz, kGuestPageSize, 12,
				                                                      &phys) == OK) {
					if (LibKernel::Memory::KernelMapDirectMemory2(&va, aligned_sz, 12, kCpuGpuRwProt,
					                                              kGuestMapFixed, phys,
					                                              kGuestPageSize) == OK) {
						dynamic_maps[p.start] = {phys, aligned_sz};
					} else {
						(void)LibKernel::Memory::KernelReleaseDirectMemory(phys, aligned_sz);
					}
				} else {
					(void)LibKernel::Memory::KernelMapFlexibleMemory(&va, aligned_sz, kCpuGpuRwProt,
					                                                 kGuestMapFixed);
				}
				break;
			}
			case EventType::MapRemove: {
				if (eh.payload_bytes < sizeof(MapPayload)) {
					break;
				}
				MapPayload p {};
				std::memcpy(&p, payload, sizeof(p));
				g_diag_phase.store(71, std::memory_order_relaxed);
				(void)LibKernel::Memory::KernelMunmap(p.start, p.size);
				if (const auto it = dynamic_maps.find(p.start); it != dynamic_maps.end()) {
					(void)LibKernel::Memory::KernelReleaseDirectMemory(it->second.phys, it->second.size);
					dynamic_maps.erase(it);
				}
				break;
			}
		}
		events_applied++;
	}
	g_diag_running.store(false, std::memory_order_release);
	watchdog.request_stop();

	// Wait briefly for in-flight GPU EOP writes to finish (bounded so a dangling WAIT_REG_MEM
	// at a truncated --frame-replay-frames boundary never blocks clean exit).
	{
		uint64_t last_raw   = g_gpu_progress.load(std::memory_order_acquire);
		uint64_t last_moved = NowNs();
		const uint64_t hard = last_moved + 2000ull * 1000000ull;
		while (NowNs() < hard) {
			const uint64_t raw = g_gpu_progress.load(std::memory_order_acquire);
			if (raw != last_raw) {
				last_raw   = raw;
				last_moved = NowNs();
			} else if (NowNs() - last_moved >= 100ull * 1000000ull) {
				break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	}
	GpuZones::g_cost_map_measuring.store(false, std::memory_order_release);
	if (GpuZones::g_cost_map_flush != nullptr) {
		GpuZones::g_cost_map_flush();
	}
	const uint64_t end_ns = NowNs();
	g_active.store(false, std::memory_order_release);

	const double measured_s =
	    measure_start != 0 ? static_cast<double>(end_ns - measure_start) / 1e9 : 0.0;
	const uint32_t measured_frames = static_cast<uint32_t>(frame_ms.size());
	const double   avg_fps =
	    (measured_frames > 0 && measured_s > 0.0) ? static_cast<double>(measured_frames) / measured_s : 0.0;

	std::vector<double> sorted_ms = frame_ms;
	std::sort(sorted_ms.begin(), sorted_ms.end());
	uint32_t over25 = 0;
	for (const double ms: frame_ms) {
		if (ms >= 25.0) {
			over25++;
		}
	}
	const double pct25 =
	    measured_frames > 0 ? 100.0 * static_cast<double>(over25) / static_cast<double>(measured_frames)
	                        : 0.0;

	const uint64_t eop_seen     = g_gpu_progress.load(std::memory_order_acquire);
	const uint64_t eop_match    = g_eop_matched.load(std::memory_order_relaxed);
	const uint64_t eop_mismatch = g_eop_mismatched.load(std::memory_order_relaxed);
	const uint64_t first_drift  = g_first_drift.load(std::memory_order_relaxed);

	std::printf("frame-replay: done frames=%u (measured=%u warmup=%u) events=%" PRIu64
	            " wall=%.2fs avg=%.2f fps p50=%.2f ms p95=%.2f ms p99=%.2f ms >=25ms=%.1f%%"
	            " eop=%" PRIu64 "/%zu (match=%" PRIu64 " mismatch=%" PRIu64 " first-drift=%s)"
	            " timeouts=%" PRIu64 "\n",
	            frames_done, measured_frames, warmup_frames, events_applied, measured_s, avg_fps,
	            Percentile(sorted_ms, 0.50), Percentile(sorted_ms, 0.95), Percentile(sorted_ms, 0.99),
	            pct25, eop_seen, g_expected_eops.size(), eop_match, eop_mismatch,
	            first_drift == UINT64_MAX ? "none" : std::to_string(first_drift).c_str(), timeouts);
	std::fflush(stdout);

	RequestWindowQuit();
}

} // namespace Libs::Graphics::FrameReplay
