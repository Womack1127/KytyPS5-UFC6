// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef KYTY_GRAPHICS_SHADER_PRECOMPILE_H_
#define KYTY_GRAPHICS_SHADER_PRECOMPILE_H_

#include "graphics/shader/recompiler/ShaderRecompiler.h"
#include "graphics/shader/shaderCompiler.h"

#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace Libs::Graphics::ShaderPrecompile {

// Recompile from code and module-affecting metadata, without reading guest memory. User SGPR
// contents and resource addresses are runtime inputs; the compiler needs only the SGPR count.
struct PermutationRecord {
	ShaderType                                   stage                 = ShaderType::Unknown;
	uint64_t                                     hash                  = 0;
	uint32_t                                     push_data_start_dword = 0;
	uint32_t                                     user_data_base        = 0;
	uint32_t                                     user_data_count       = 0;
	uint32_t                                     wave_size             = 64;
	std::vector<uint32_t>                        code;
	std::vector<uint32_t>                        back_code;
	ShaderRecompiler::IR::ResourceSpecialization specialization;
	std::variant<ShaderVertexInputInfo, ShaderPixelInputInfo, ShaderComputeInputInfo> info;
};

template <typename Info>
PermutationRecord Capture(const ShaderParams&                                 params,
                          const ShaderRecompiler::CompileOptions&             options,
                          const ShaderRecompiler::IR::ResourceSpecialization& specialization,
                          uint32_t push_data_start_dword, const Info& info) {
	PermutationRecord record;
	record.stage                 = options.stage;
	record.hash                  = options.shader_hash;
	record.push_data_start_dword = push_data_start_dword;
	record.user_data_base        = options.user_data_base;
	record.user_data_count       = static_cast<uint32_t>(options.user_data.size());
	record.wave_size             = options.wave_size;
	record.code.assign(params.code.begin(), params.code.end());
	record.back_code.assign(params.back_code.begin(), params.back_code.end());
	record.specialization = specialization;
	record.info           = info;
	std::visit([](auto& stage) { stage.stage = {}; }, record.info);
	return record;
}

// The codec writes individual scalars in little-endian order. It never copies a C++ object's
// representation, padding, runtime pointers, or vertex descriptor/buffer addresses.
bool Encode(const PermutationRecord& record, std::vector<uint8_t>& bytes);
bool Decode(std::span<const uint8_t> bytes, PermutationRecord& record);

// Reads every valid record of a journal without opening it for appending or checking its key
// (offline tools); `key` receives the journal's key. Stops at the first damaged record.
std::vector<PermutationRecord> ReadJournal(const std::filesystem::path& path,
                                           std::string*                 key = nullptr);

struct MapRebuildStats {
	uint32_t total_records   = 0;
	uint32_t rebuilt_records = 0;
	uint32_t total_blobs     = 0;
	uint32_t verified_blobs  = 0;
	uint32_t failed_blobs    = 0;
	uint32_t skipped_records = 0;
};

// Deterministic 128-bit hex digest matching tools/shader-map/build_map.py:blob_digest128.
[[nodiscard]] std::string Digest128Hex(std::span<const uint8_t> data);

// The journal version a shader_map.json has to name (its "journal_version").
[[nodiscard]] uint32_t JournalFormatVersion();

// Rebuilds v10 PermutationRecords from a code-free shader_map.json and the user's own game
// files under `game_root`, verifying every 128-bit blob digest before use.
std::vector<PermutationRecord> RebuildJournalFromMap(const std::filesystem::path& map_path,
                                                     const std::filesystem::path& game_root,
                                                     MapRebuildStats*             stats = nullptr);

// A journal belongs to one PipelineCache; its caller serializes Append/Close with that cache.
// Open validates the header/checksums and repairs a torn tail before permitting appends. A
// failed repair leaves recording disabled, while previously validated records can still replay.
class Journal {
public:
	Journal() = default;
	~Journal() { Close(); }
	Journal(const Journal&)            = delete;
	Journal& operator=(const Journal&) = delete;

	// A journal with another key (an older build) starts over empty, but its records are still
	// returned with `carried` set: the caller replays them and appends the ones that still fit.
	std::vector<PermutationRecord> Open(const std::filesystem::path& path, std::string_view key,
	                                    bool* carried = nullptr);
	bool                           Append(const PermutationRecord& record, bool flush = true);
	bool                           Flush();
	void                           Close();
	[[nodiscard]] bool             IsOpen() const { return m_out.is_open(); }
	[[nodiscard]] uint64_t         RecordedCount() const { return m_count; }

private:
	std::ofstream m_out;
	uint64_t      m_count = 0;
	uint64_t      m_bytes = 0;
};

} // namespace Libs::Graphics::ShaderPrecompile

#endif
