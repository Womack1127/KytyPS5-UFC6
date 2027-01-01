// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/host_gpu/renderer/pipeline/shaderPrecompile.h"

#include "common/file.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <type_traits>
#include <unordered_map>
#include <xxhash.h>

namespace Libs::Graphics::ShaderPrecompile {
namespace {

constexpr std::array<uint8_t, 8> Magic {'K', 'Y', 'T', 'Y', 'S', 'H', 'D', 'R'};
constexpr uint32_t               FormatVersion  = 10; // 10: pixel ps_perspective_sample_vgpr, ps_front_face_all_bits; 9:pixel target_half_float_mask, image clamp_half_float; 4: vertex buffer_index, pixel alpha_blend_source_remap; 5: pixel alpha_blend_source; 6: bindless images; 7: pixel id_buffer_slot; 8: compute float_mode and lds_storage, mesh fast_launch, indirect buffers.
constexpr uint32_t               MaxCodeWords   = 256u * 1024u;
constexpr uint32_t               MaxRecordBytes = 4u * 1024u * 1024u;
constexpr uint64_t               MaxFileBytes   = 256u * 1024u * 1024u;
constexpr uint32_t               MaxRecords     = 32768u;
constexpr uint32_t               MaxKeyBytes    = 4096u;

struct Encoder {
	std::vector<uint8_t> bytes;
	bool                 ok = true;

	void Word(uint32_t value) {
		for (uint32_t shift = 0; shift != 32; shift += 8) {
			bytes.push_back(static_cast<uint8_t>(value >> shift));
		}
	}
	void Wide(uint64_t value) {
		Word(static_cast<uint32_t>(value));
		Word(static_cast<uint32_t>(value >> 32u));
	}
	template <typename T>
	void Value(T& value) {
		if constexpr (std::is_array_v<T>) {
			for (auto& element: value)
				Value(element);
		} else if constexpr (std::is_same_v<T, float>) {
			Word(std::bit_cast<uint32_t>(value));
		} else {
			static_assert(std::is_integral_v<T> || std::is_enum_v<T>);
			static_assert(sizeof(T) <= sizeof(uint32_t));
			Word(static_cast<uint32_t>(value));
		}
	}
	template <typename... T>
	void operator()(T&... value) {
		(Value(value), ...);
	}
	void Words(std::vector<uint32_t>& words) {
		if (words.size() > MaxCodeWords) {
			ok = false;
			return;
		}
		Word(static_cast<uint32_t>(words.size()));
		for (auto word: words)
			Word(word);
	}
};

struct Decoder {
	std::span<const uint8_t> bytes;
	size_t                   offset = 0;
	bool                     ok     = true;

	[[nodiscard]] size_t Remaining() const { return bytes.size() - offset; }
	uint32_t             Word() {
		if (!ok || Remaining() < 4u) {
			ok = false;
			return 0;
		}
		uint32_t result = 0;
		for (uint32_t shift = 0; shift != 32; shift += 8) {
			result |= static_cast<uint32_t>(bytes[offset++]) << shift;
		}
		return result;
	}
	uint64_t Wide() {
		const auto low = Word();
		return low | (static_cast<uint64_t>(Word()) << 32u);
	}
	template <typename T>
	void Value(T& value) {
		if constexpr (std::is_array_v<T>) {
			for (auto& element: value)
				Value(element);
		} else {
			const auto bits = Word();
			if constexpr (std::is_same_v<T, bool>) {
				if (bits > 1u) ok = false;
				value = bits != 0;
			} else if constexpr (std::is_same_v<T, float>) {
				value = std::bit_cast<float>(bits);
			} else if constexpr (std::is_enum_v<T>) {
				value = static_cast<T>(bits);
				if (static_cast<uint32_t>(value) != bits) ok = false;
			} else if constexpr (std::is_signed_v<T>) {
				static_assert(sizeof(T) == sizeof(uint32_t));
				value = std::bit_cast<T>(bits);
			} else {
				static_assert(std::is_integral_v<T> && sizeof(T) <= sizeof(uint32_t));
				if (bits > std::numeric_limits<T>::max()) ok = false;
				value = static_cast<T>(bits);
			}
		}
	}
	template <typename... T>
	void operator()(T&... value) {
		(Value(value), ...);
	}
	void Words(std::vector<uint32_t>& words) {
		const auto count = Word();
		if (!ok || count > MaxCodeWords || count > Remaining() / 4u) {
			ok = false;
			return;
		}
		words.resize(count);
		for (auto& word: words)
			word = Word();
	}
};

template <typename Archive>
void Fields(Archive& a, ShaderWorkgroupInputInfo& i) {
	a(i.threads_num, i.lds_size_dwords, i.scratch_size_dwords, i.host_subgroup_size, i.wave_size);
}

template <typename Archive>
void Fields(Archive& a, ShaderVertexInputInfo& i) {
	a(i.logical_stage, i.resources_num, i.fetch_attrib_reg, i.fetch_buffer_reg, i.buffers_num,
	  i.wave_size, i.scratch_size_dwords, i.pa_cl_vs_out_cntl);
	if (i.resources_num < 0 || i.resources_num > ShaderVertexInputInfo::RES_MAX ||
	    i.buffers_num < 0 || i.buffers_num > ShaderVertexInputInfo::RES_MAX) {
		a.ok = false;
		return;
	}
	for (int n = 0; n < i.resources_num; ++n) {
		// Only descriptor shape participates in vertex translation. Never persist Base48 or
		// the runtime record count; restoring these fields to zero is deliberate.
		auto high = i.resources[n].fields[1] & 0xffff0000u;
		a(high, i.resources[n].fields[3]);
		i.resources[n].fields[0] = 0;
		i.resources[n].fields[1] = high & 0xffff0000u;
		i.resources[n].fields[2] = 0;
		auto& d                  = i.resources_dst[n];
		a(d.register_start, d.registers_num, d.attr_id, d.fetch_index, d.buffer_index);
	}
	for (int n = 0; n < i.buffers_num; ++n) {
		auto& b = i.buffers[n];
		a(b.stride, b.fetch_index);
		b.addr        = 0;
		b.num_records = 0;
	}
	a(i.clip_space.scale, i.clip_space.offset, i.clip_space.half_extent, i.clip_space.enabled);
	Fields(a, static_cast<ShaderWorkgroupInputInfo&>(i.mesh));
	a(i.mesh.input_primitive, i.mesh.primitives_per_group, i.mesh.vertices_per_group,
	  i.mesh.max_vertices, i.mesh.max_primitives, i.mesh.provoking_vertex, i.mesh.fast_launch);
	a(i.tess.input_control_points, i.tess.output_control_points, i.tess.ls_stride, i.tess.hs_stride,
	  i.tess.domain, i.tess.partitioning, i.tess.output_topology);
	a(i.fetch_external, i.fetch_embedded);
}

template <typename Archive>
void Fields(Archive& a, ShaderPixelInputInfo& i) {
	a(i.interpolator_settings, i.input_num, i.wave_size, i.ps_system_input_base,
	  i.custom_interpolation_mask, i.ps_perspective_center_vgpr, i.ps_perspective_centroid_vgpr,
	  i.target_output_mode);
	for (auto& mapping: i.target_export_mapping)
		a(mapping.packed);
	a(i.scratch_size_dwords, i.ps_pos_x, i.ps_pos_y, i.ps_pos_z, i.ps_pos_w, i.ps_front_face,
	  i.ps_ancillary, i.ps_no_perspective, i.ps_pixel_kill_enable, i.ps_depth_export_enable,
	  i.ps_sample_mask_export_enable, i.ps_sample_shading, i.dual_source_blending);
	// One value for both, as records made before ps_early_z_forced have it.
	uint32_t early_z = (i.ps_early_z ? 1u : 0u) | (i.ps_early_z_forced ? 2u : 0u);
	a(early_z);
	i.ps_early_z        = (early_z & 1u) != 0;
	i.ps_early_z_forced = (early_z & 2u) != 0;
	a(i.ps_execute_on_noop, i.alpha_blend_source, i.id_buffer_slot, i.target_half_float_mask);
	// Both are part of the program key; without them a replayed module never matches a live lookup.
	a(i.ps_perspective_sample_vgpr, i.ps_front_face_all_bits);
}

template <typename Archive>
void Fields(Archive& a, ShaderComputeInputInfo& i) {
	Fields(a, static_cast<ShaderWorkgroupInputInfo&>(i));
	// Dispatch sizes are runtime-only; the module uses declared threads_num.
	// float_mode is part of the program key; lds_storage is decided by the live path from the
	// device's shared memory limit and changes the module.
	a(i.group_id, i.dispatch_thread_dimensions, i.thread_ids_num, i.workgroup_register,
	  i.tg_size_en, i.float_mode, i.lds_storage);
}

template <typename Archive>
void Specialization(Archive& a, ShaderRecompiler::IR::ResourceSpecialization& s) {
	uint32_t count = static_cast<uint32_t>(s.buffers.size());
	a(count);
	if (count > ShaderRecompiler::IR::ShaderInfo::MaxBuffers) {
		a.ok = false;
		return;
	}
	s.buffers.resize(count);
	for (auto& b: s.buffers)
		a(b.packed_stride, b.descriptor_format, b.descriptor_swizzle, b.zero_stride_oob,
		  b.indirect_root, b.indirect_mapping_offset, b.indirect_search_iterations);
	count = static_cast<uint32_t>(s.images.size());
	a(count);
	if (count > ShaderRecompiler::IR::ShaderInfo::MaxImages) {
		a.ok = false;
		return;
	}
	s.images.resize(count);
	for (auto& i: s.images) {
		a(i.numeric_class, i.dimension, i.mip_count, i.conversion_format, i.shader_swizzle,
		  i.indirect_root, i.indirect_mapping_offset, i.indirect_search_iterations, i.cube,
		  i.fmask, i.bindless, i.clamp_half_float);
	}
}

bool IsVertexStage(ShaderType stage) {
	return stage == ShaderType::Vertex || stage == ShaderType::Mesh || stage == ShaderType::Local ||
	       stage == ShaderType::TessellationControl || stage == ShaderType::TessellationEvaluation;
}

bool Valid(const PermutationRecord& r) {
	if (r.code.empty() || r.code.size() > MaxCodeWords || r.back_code.size() > MaxCodeWords ||
	    r.user_data_count > ShaderParams {}.user_data.size() || r.user_data_base > 64u ||
	    (r.wave_size != 32u && r.wave_size != 64u) ||
	    (r.push_data_start_dword > ShaderRecompiler::IR::PushData::DwordCount &&
	     r.push_data_start_dword != ShaderRecompiler::IR::PushData::NoStart))
		return false;
	if (r.specialization.buffers.size() > ShaderRecompiler::IR::ShaderInfo::MaxBuffers ||
	    r.specialization.images.size() > ShaderRecompiler::IR::ShaderInfo::MaxImages)
		return false;
	for (const auto& b: r.specialization.buffers) {
		if (static_cast<uint32_t>(b.descriptor_format) > 0x1ffu || b.descriptor_swizzle > 0xfffu ||
		    (b.indirect_root != ShaderRecompiler::IR::BufferResource::NoIndirectBuffer &&
		     b.indirect_root >= r.specialization.buffers.size()) ||
		    b.indirect_search_iterations > 32u)
			return false;
	}
	for (const auto& i: r.specialization.images) {
		if (static_cast<uint32_t>(i.numeric_class) > 3u ||
		    static_cast<uint32_t>(i.dimension) > 7u || i.mip_count == 0 || i.mip_count > 16u ||
		    static_cast<uint32_t>(i.conversion_format) > 0x1ffu || i.shader_swizzle > 0xfffu ||
		    (i.indirect_root != ShaderRecompiler::IR::ImageResource::NoIndirectImage &&
		     i.indirect_root >= r.specialization.images.size()) ||
		    i.indirect_search_iterations > 32u)
			return false;
	}
	if (const auto* i = std::get_if<ShaderVertexInputInfo>(&r.info)) {
		if (!IsVertexStage(r.stage) || i->logical_stage != r.stage || i->resources_num < 0 ||
		    i->resources_num > ShaderVertexInputInfo::RES_MAX || i->buffers_num < 0 ||
		    i->buffers_num > ShaderVertexInputInfo::RES_MAX ||
		    (i->wave_size != 32u && i->wave_size != 64u))
			return false;
		const auto expected_wave = r.stage == ShaderType::Mesh                  ? i->mesh.wave_size
		                           : r.stage == ShaderType::TessellationControl ? 64u
		                                                                        : i->wave_size;
		if (r.wave_size != expected_wave) return false;
		for (int n = 0; n < i->resources_num; ++n) {
			const auto& d = i->resources_dst[n];
			if (d.register_start < 0 || d.register_start > 255 || d.registers_num < 0 ||
			    d.registers_num > 4 || d.attr_id < -1 || d.attr_id >= 32 || d.buffer_index < 0 ||
			    d.buffer_index >= i->buffers_num)
				return false;
		}
		return true;
	}
	if (const auto* i = std::get_if<ShaderPixelInputInfo>(&r.info)) {
		return r.stage == ShaderType::Pixel && i->input_num <= 32u && i->wave_size == r.wave_size &&
		       i->ps_system_input_base <= 255u &&
		       (i->ps_perspective_center_vgpr == UINT32_MAX ||
		        i->ps_perspective_center_vgpr < 255u) &&
		       (i->ps_perspective_centroid_vgpr == UINT32_MAX ||
		        i->ps_perspective_centroid_vgpr < 255u) &&
		       (i->ps_perspective_sample_vgpr == UINT32_MAX || i->ps_perspective_sample_vgpr < 255u);
	}
	const auto& i = std::get<ShaderComputeInputInfo>(r.info);
	return r.stage == ShaderType::Compute && i.wave_size == r.wave_size &&
	       (i.host_subgroup_size == 32u || i.host_subgroup_size == 64u) && i.thread_ids_num >= 0 &&
	       i.thread_ids_num <= 3 && i.workgroup_register >= 0 && i.workgroup_register <= 104;
}

bool Write(std::ofstream& out, std::span<const uint8_t> bytes) {
	out.write(reinterpret_cast<const char*>(bytes.data()),
	          static_cast<std::streamsize>(bytes.size()));
	return static_cast<bool>(out);
}

} // namespace

bool Encode(const PermutationRecord& record, std::vector<uint8_t>& bytes) {
	bytes.clear();
	if (!Valid(record)) return false;
	// Fields is shared by reader and writer. The writer changes only this temporary's
	// runtime address fields, ensuring those cannot accidentally enter the persistent format.
	auto    r = record;
	Encoder a;
	a(r.stage);
	a.Wide(r.hash);
	a(r.push_data_start_dword, r.user_data_base, r.user_data_count, r.wave_size);
	a.Words(r.code);
	a.Words(r.back_code);
	Specialization(a, r.specialization);
	std::visit([&](auto& i) { Fields(a, i); }, r.info);
	if (!a.ok || a.bytes.size() > MaxRecordBytes) return false;
	bytes = std::move(a.bytes);
	return true;
}

bool Decode(std::span<const uint8_t> bytes, PermutationRecord& record) {
	if (bytes.empty() || bytes.size() > MaxRecordBytes) return false;
	Decoder           a {bytes};
	PermutationRecord r;
	a(r.stage);
	r.hash = a.Wide();
	a(r.push_data_start_dword, r.user_data_base, r.user_data_count, r.wave_size);
	a.Words(r.code);
	a.Words(r.back_code);
	Specialization(a, r.specialization);
	if (IsVertexStage(r.stage))
		r.info = ShaderVertexInputInfo {};
	else if (r.stage == ShaderType::Pixel)
		r.info = ShaderPixelInputInfo {};
	else if (r.stage == ShaderType::Compute)
		r.info = ShaderComputeInputInfo {};
	else
		return false;
	std::visit([&](auto& i) { Fields(a, i); }, r.info);
	if (!a.ok || a.Remaining() != 0 || !Valid(r)) return false;
	record = std::move(r);
	return true;
}

std::vector<PermutationRecord> Journal::Open(const std::filesystem::path& path,
                                             std::string_view key, bool* carried) {
	if (carried != nullptr) *carried = false;
	Close();
	m_out.clear();
	m_count = 0;
	m_bytes = 0;
	std::vector<PermutationRecord> records;
	if (path.empty() || key.empty() || key.size() > MaxKeyBytes) return records;

	Encoder header;
	header.bytes.insert(header.bytes.end(), Magic.begin(), Magic.end());
	header.Word(FormatVersion);
	header.Word(static_cast<uint32_t>(key.size()));
	header.bytes.insert(header.bytes.end(), key.begin(), key.end());
	std::error_code ec;
	const auto      size = std::filesystem::file_size(path, ec);
	if (ec && ec != std::errc::no_such_file_or_directory) return records;
	bool   compatible = false;
	size_t accepted   = 0;
	if (!ec && size > MaxFileBytes) return records;
	if (!ec && size >= header.bytes.size()) {
		std::ifstream in(path, std::ios::binary);
		if (!in) return records;
		std::vector<uint8_t> blob(static_cast<size_t>(size));
		in.read(reinterpret_cast<char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
		if (!in) return records;
		compatible = std::equal(header.bytes.begin(), header.bytes.end(), blob.begin());
		if (compatible) {
			Decoder envelope {blob, header.bytes.size()};
			accepted = envelope.offset;
			while (envelope.Remaining() != 0 && records.size() < MaxRecords) {
				const auto bytes    = envelope.Word();
				const auto checksum = envelope.Wide();
				if (!envelope.ok || bytes == 0 || bytes > MaxRecordBytes ||
				    bytes > envelope.Remaining())
					break;
				const auto        body = std::span(blob).subspan(envelope.offset, bytes);
				PermutationRecord record;
				if (XXH3_64bits(body.data(), body.size()) != checksum || !Decode(body, record))
					break;
				records.push_back(std::move(record));
				envelope.offset += bytes;
				accepted = envelope.offset;
			}
		}
	}
	if (compatible) {
		if (accepted != size) {
			std::filesystem::resize_file(path, accepted, ec);
			if (ec) return records;
		}
		m_out.open(path, std::ios::binary | std::ios::app);
		m_bytes = accepted;
	} else {
		// The records hold guest code, not translations: a new build can translate them again.
		if (!ec && carried != nullptr) {
			records = ReadJournal(path);
			*carried = !records.empty();
		}
		ec.clear();
		if (!path.parent_path().empty())
			std::filesystem::create_directories(path.parent_path(), ec);
		if (ec) return records;
		m_out.open(path, std::ios::binary | std::ios::trunc);
		if (!m_out || !Write(m_out, header.bytes)) {
			Close();
			return records;
		}
		m_out.flush();
		if (!m_out) {
			Close();
			return records;
		}
		m_bytes = header.bytes.size();
	}
	m_count = compatible ? records.size() : 0;
	return records;
}

std::vector<PermutationRecord> ReadJournal(const std::filesystem::path& path, std::string* key) {
	std::vector<PermutationRecord> records;
	std::error_code                ec;
	const auto                     size = std::filesystem::file_size(path, ec);
	if (ec || size > MaxFileBytes) return records;
	std::ifstream in(path, std::ios::binary);
	if (!in) return records;
	std::vector<uint8_t> blob(static_cast<size_t>(size));
	in.read(reinterpret_cast<char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
	if (!in || blob.size() < Magic.size() || !std::equal(Magic.begin(), Magic.end(), blob.begin()))
		return records;
	Decoder envelope {blob, Magic.size()};
	const auto version    = envelope.Word();
	const auto key_length = envelope.Word();
	if (!envelope.ok || version != FormatVersion || key_length > MaxKeyBytes ||
	    key_length > envelope.Remaining())
		return records;
	if (key != nullptr) {
		key->assign(reinterpret_cast<const char*>(blob.data() + envelope.offset), key_length);
	}
	envelope.offset += key_length;
	while (envelope.Remaining() != 0 && records.size() < MaxRecords) {
		const auto bytes    = envelope.Word();
		const auto checksum = envelope.Wide();
		if (!envelope.ok || bytes == 0 || bytes > MaxRecordBytes || bytes > envelope.Remaining())
			break;
		const auto        body = std::span(blob).subspan(envelope.offset, bytes);
		PermutationRecord record;
		if (XXH3_64bits(body.data(), body.size()) != checksum || !Decode(body, record)) break;
		records.push_back(std::move(record));
		envelope.offset += bytes;
	}
	return records;
}

bool Journal::Append(const PermutationRecord& record, bool flush) {
	if (!IsOpen() || m_count >= MaxRecords) return false;
	std::vector<uint8_t> body;
	if (!Encode(record, body)) return false;
	Encoder envelope;
	envelope.Word(static_cast<uint32_t>(body.size()));
	envelope.Wide(XXH3_64bits(body.data(), body.size()));
	const auto bytes = envelope.bytes.size() + body.size();
	if (bytes > MaxFileBytes - m_bytes) return false;
	if (!Write(m_out, envelope.bytes) || !Write(m_out, body)) {
		Close();
		return false;
	}
	if (flush) {
		// Preserve complete records across a later crash. On an I/O failure stop appending; the
		// next Open can repair the tail instead of splicing subsequent records into damaged data.
		m_out.flush();
		if (!m_out) {
			Close();
			return false;
		}
	}
	m_bytes += bytes;
	++m_count;
	return true;
}

bool Journal::Flush() {
	if (!IsOpen()) return false;
	m_out.flush();
	if (!m_out) {
		Close();
		return false;
	}
	return true;
}

void Journal::Close() {
	if (m_out.is_open()) {
		m_out.flush();
		m_out.close();
	}
}

uint32_t JournalFormatVersion() {
	return FormatVersion;
}

std::string Digest128Hex(std::span<const uint8_t> data) {
	uint64_t h1 = 0xCBF29CE484222325ull;
	uint64_t h2 = 0x9E3779B97F4A7C15ull ^ static_cast<uint64_t>(data.size());
	for (const uint8_t b: data) {
		h1 = (h1 ^ b) * 0x100000001B3ull;
		h2 = ((h2 ^ static_cast<uint8_t>(b + 0x51u)) * 0x9E3779B185EBCA87ull) ^ (h2 >> 29u);
	}
	char buf[33];
	std::snprintf(buf, sizeof(buf), "%016llx%016llx", static_cast<unsigned long long>(h1),
	              static_cast<unsigned long long>(h2));
	return std::string(buf, 32);
}

namespace {

bool Base64Decode(std::string_view in, std::vector<uint8_t>& out) {
	out.clear();
	out.reserve((in.size() * 3u) / 4u);
	auto val = [](unsigned char c) -> int {
		if (c >= 'A' && c <= 'Z') return c - 'A';
		if (c >= 'a' && c <= 'z') return c - 'a' + 26;
		if (c >= '0' && c <= '9') return c - '0' + 52;
		if (c == '+') return 62;
		if (c == '/') return 63;
		return -1;
	};
	uint32_t acc = 0;
	int      bits = -8;
	for (const unsigned char c: in) {
		if (c == '=' || std::isspace(c)) continue;
		const int d = val(c);
		if (d < 0) return false;
		acc = (acc << 6u) | static_cast<uint32_t>(d);
		bits += 6;
		if (bits >= 0) {
			out.push_back(static_cast<uint8_t>((acc >> static_cast<uint32_t>(bits)) & 0xFFu));
			bits -= 8;
		}
	}
	return true;
}

bool IsSafeRelativePath(std::string_view rel) {
	if (rel.empty() || rel.front() == '/' || rel.front() == '\\') return false;
	if (rel.size() >= 2u && rel[1] == ':') return false;
	const std::filesystem::path p(rel);
	if (p.is_absolute()) return false;
	for (const auto& part: p) {
		if (part == "..") return false;
	}
	return true;
}

// Minimal strict JSON scanner for shader_map.json (objects, arrays, strings, uint64).
struct JsonCursor {
	std::string_view src;
	size_t           pos = 0;
	bool             ok  = true;

	void SkipWs() {
		while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos]))) ++pos;
	}
	bool Consume(char c) {
		SkipWs();
		if (pos >= src.size() || src[pos] != c) {
			ok = false;
			return false;
		}
		++pos;
		return true;
	}
	bool Peek(char c) {
		SkipWs();
		return pos < src.size() && src[pos] == c;
	}
	bool ReadString(std::string& out) {
		out.clear();
		if (!Consume('"')) return false;
		while (pos < src.size()) {
			const char c = src[pos++];
			if (c == '"') return true;
			if (c == '\\') {
				if (pos >= src.size()) { ok = false; return false; }
				const char esc = src[pos++];
				switch (esc) {
					case '"': case '\\': case '/': out.push_back(esc); break;
					case 'b': out.push_back('\b'); break;
					case 'f': out.push_back('\f'); break;
					case 'n': out.push_back('\n'); break;
					case 'r': out.push_back('\r'); break;
					case 't': out.push_back('\t'); break;
					default: ok = false; return false;
				}
			} else {
				out.push_back(c);
			}
		}
		ok = false;
		return false;
	}
	bool ReadUint64(uint64_t& out) {
		SkipWs();
		if (pos >= src.size() || !std::isdigit(static_cast<unsigned char>(src[pos]))) {
			ok = false;
			return false;
		}
		uint64_t v = 0;
		while (pos < src.size() && std::isdigit(static_cast<unsigned char>(src[pos]))) {
			v = v * 10u + static_cast<uint64_t>(src[pos++] - '0');
		}
		out = v;
		return true;
	}
	bool SkipValue() {
		SkipWs();
		if (pos >= src.size()) { ok = false; return false; }
		const char c = src[pos];
		if (c == '"') { std::string tmp; return ReadString(tmp); }
		if (c == '{') {
			++pos;
			if (Peek('}')) return Consume('}');
			for (;;) {
				std::string k;
				if (!ReadString(k) || !Consume(':') || !SkipValue()) return false;
				if (Peek(',')) { Consume(','); continue; }
				return Consume('}');
			}
		}
		if (c == '[') {
			++pos;
			if (Peek(']')) return Consume(']');
			for (;;) {
				if (!SkipValue()) return false;
				if (Peek(',')) { Consume(','); continue; }
				return Consume(']');
			}
		}
		while (pos < src.size() && src[pos] != ',' && src[pos] != '}' && src[pos] != ']' &&
		       !std::isspace(static_cast<unsigned char>(src[pos]))) {
			++pos;
		}
		return true;
	}
};

struct MapBlobLoc {
	std::string                               file;
	uint64_t                                  size = 0;
	std::vector<std::pair<uint64_t, uint64_t>> segments;
};

struct MapRecordEntry {
	uint64_t    shader_hash           = 0;
	uint32_t    stage                 = 0;
	uint32_t    push_data_start_dword = 0;
	uint32_t    user_data_base        = 0;
	uint32_t    user_data_count       = 0;
	uint32_t    wave_size             = 64;
	std::string code_digest;
	uint32_t    code_size             = 0;
	std::string back_code_digest;
	uint32_t    back_code_size        = 0;
	std::string meta_b64;
};

} // namespace

std::vector<PermutationRecord> RebuildJournalFromMap(const std::filesystem::path& map_path,
                                                     const std::filesystem::path& game_root,
                                                     MapRebuildStats*             stats) {
	MapRebuildStats                local_stats {};
	std::vector<PermutationRecord> result;
	auto                           finish = [&] {
		if (stats != nullptr) *stats = local_stats;
		return result;
	};
	if (map_path.empty() || game_root.empty()) return finish();
	std::ifstream in(map_path, std::ios::binary);
	if (!in) return finish();
	std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	if (text.empty()) return finish();

	uint64_t                                   format_version  = 0;
	uint64_t                                   journal_version = 0;
	std::unordered_map<std::string, MapBlobLoc> blob_locs;
	std::vector<MapRecordEntry>                 entries;

	JsonCursor cur {text};
	if (!cur.Consume('{')) return finish();
	while (cur.ok && !cur.Peek('}')) {
		std::string key;
		if (!cur.ReadString(key) || !cur.Consume(':')) return finish();
		if (key == "format_version") {
			cur.ReadUint64(format_version);
		} else if (key == "journal_version") {
			cur.ReadUint64(journal_version);
		} else if (key == "blobs") {
			if (!cur.Consume('{')) return finish();
			while (cur.ok && !cur.Peek('}')) {
				std::string digest;
				if (!cur.ReadString(digest) || !cur.Consume(':') || !cur.Consume('{')) return finish();
				MapBlobLoc loc {};
				while (cur.ok && !cur.Peek('}')) {
					std::string fk;
					if (!cur.ReadString(fk) || !cur.Consume(':')) return finish();
					if (fk == "file") {
						cur.ReadString(loc.file);
					} else if (fk == "size") {
						cur.ReadUint64(loc.size);
					} else if (fk == "segments") {
						if (!cur.Consume('[')) return finish();
						while (cur.ok && !cur.Peek(']')) {
							uint64_t off = 0, len = 0;
							if (!cur.Consume('[') || !cur.ReadUint64(off) || !cur.Consume(',') ||
							    !cur.ReadUint64(len) || !cur.Consume(']'))
								return finish();
							loc.segments.emplace_back(off, len);
							if (cur.Peek(',')) cur.Consume(',');
						}
						cur.Consume(']');
					} else {
						cur.SkipValue();
					}
					if (cur.Peek(',')) cur.Consume(',');
				}
				cur.Consume('}');
				blob_locs.emplace(std::move(digest), std::move(loc));
				if (cur.Peek(',')) cur.Consume(',');
			}
			cur.Consume('}');
		} else if (key == "records") {
			if (!cur.Consume('[')) return finish();
			while (cur.ok && !cur.Peek(']') && entries.size() < MaxRecords) {
				if (!cur.Consume('{')) return finish();
				MapRecordEntry rec {};
				while (cur.ok && !cur.Peek('}')) {
					std::string rk;
					if (!cur.ReadString(rk) || !cur.Consume(':')) return finish();
					uint64_t num = 0;
					std::string str;
					if (rk == "shader_hash") {
						if (cur.ReadString(str)) rec.shader_hash = std::strtoull(str.c_str(), nullptr, 16);
					} else if (rk == "stage") {
						if (cur.ReadUint64(num)) rec.stage = static_cast<uint32_t>(num);
					} else if (rk == "push_data_start_dword") {
						if (cur.ReadUint64(num)) rec.push_data_start_dword = static_cast<uint32_t>(num);
					} else if (rk == "user_data_base") {
						if (cur.ReadUint64(num)) rec.user_data_base = static_cast<uint32_t>(num);
					} else if (rk == "user_data_count") {
						if (cur.ReadUint64(num)) rec.user_data_count = static_cast<uint32_t>(num);
					} else if (rk == "wave_size") {
						if (cur.ReadUint64(num)) rec.wave_size = static_cast<uint32_t>(num);
					} else if (rk == "code_digest") {
						cur.ReadString(rec.code_digest);
					} else if (rk == "code_size") {
						if (cur.ReadUint64(num)) rec.code_size = static_cast<uint32_t>(num);
					} else if (rk == "back_code_digest") {
						cur.ReadString(rec.back_code_digest);
					} else if (rk == "back_code_size") {
						if (cur.ReadUint64(num)) rec.back_code_size = static_cast<uint32_t>(num);
					} else if (rk == "meta_b64") {
						cur.ReadString(rec.meta_b64);
					} else {
						cur.SkipValue();
					}
					if (cur.Peek(',')) cur.Consume(',');
				}
				cur.Consume('}');
				entries.push_back(std::move(rec));
				if (cur.Peek(',')) cur.Consume(',');
			}
			cur.Consume(']');
		} else {
			cur.SkipValue();
		}
		if (cur.Peek(',')) cur.Consume(',');
	}
	if (!cur.ok || format_version != 1u || journal_version != FormatVersion) return finish();

	local_stats.total_blobs   = static_cast<uint32_t>(blob_locs.size());
	local_stats.total_records = static_cast<uint32_t>(entries.size());

	// Read and digest-verify every unique blob once from the user's own game files.
	std::unordered_map<std::string, std::vector<uint8_t>> verified;
	verified.reserve(blob_locs.size());
	// Through Common::File, which also reads members of a game archive (game_root "game.zar!").
	std::unordered_map<std::string, Common::File> open_files;
	for (const auto& [digest, loc]: blob_locs) {
		if (loc.size == 0 || (loc.size % 4u) != 0 || loc.size > uint64_t {MaxCodeWords} * 4u ||
		    loc.segments.empty() || !IsSafeRelativePath(loc.file)) {
			++local_stats.failed_blobs;
			continue;
		}
		auto& f = open_files[loc.file];
		if (f.IsInvalid()) {
			f.Open(game_root / std::filesystem::path(loc.file), Common::File::Mode::Read);
		}
		if (f.IsInvalid()) {
			++local_stats.failed_blobs;
			continue;
		}
		const auto file_size = f.Size();
		std::vector<uint8_t> buf;
		buf.reserve(static_cast<size_t>(loc.size));
		bool seg_ok = true;
		for (const auto& [off, len]: loc.segments) {
			if (len == 0 || buf.size() + len > loc.size) { seg_ok = false; break; }
			const size_t prev = buf.size();
			buf.resize(prev + static_cast<size_t>(len));
			uint32_t got = 0;
			if (off > file_size || len > file_size - off || !f.Seek(off)) { seg_ok = false; break; }
			f.Read(buf.data() + prev, static_cast<uint32_t>(len), &got);
			if (got != len) { seg_ok = false; break; }
		}
		if (!seg_ok || buf.size() != loc.size || Digest128Hex(buf) != digest) {
			++local_stats.failed_blobs;
			continue;
		}
		++local_stats.verified_blobs;
		verified.emplace(digest, std::move(buf));
	}

	result.reserve(entries.size());
	for (const auto& e: entries) {
		const auto code_it = verified.find(e.code_digest);
		if (code_it == verified.end() || code_it->second.size() != e.code_size) {
			++local_stats.skipped_records;
			continue;
		}
		const std::vector<uint8_t>* back_ptr = nullptr;
		if (!e.back_code_digest.empty()) {
			const auto back_it = verified.find(e.back_code_digest);
			if (back_it == verified.end() || back_it->second.size() != e.back_code_size) {
				++local_stats.skipped_records;
				continue;
			}
			back_ptr = &back_it->second;
		}
		std::vector<uint8_t> meta;
		if (!Base64Decode(e.meta_b64, meta)) {
			++local_stats.skipped_records;
			continue;
		}
		// Reassemble v10 record body and validate through the canonical Decode() path.
		Encoder body;
		body.Word(e.stage);
		body.Wide(e.shader_hash);
		body.Word(e.push_data_start_dword);
		body.Word(e.user_data_base);
		body.Word(e.user_data_count);
		body.Word(e.wave_size);
		body.Word(static_cast<uint32_t>(code_it->second.size() / 4u));
		body.bytes.insert(body.bytes.end(), code_it->second.begin(), code_it->second.end());
		if (back_ptr != nullptr) {
			body.Word(static_cast<uint32_t>(back_ptr->size() / 4u));
			body.bytes.insert(body.bytes.end(), back_ptr->begin(), back_ptr->end());
		} else {
			body.Word(0u);
		}
		body.bytes.insert(body.bytes.end(), meta.begin(), meta.end());

		PermutationRecord record;
		if (!Decode(body.bytes, record)) {
			++local_stats.skipped_records;
			continue;
		}
		result.push_back(std::move(record));
		++local_stats.rebuilt_records;
	}
	return finish();
}

} // namespace Libs::Graphics::ShaderPrecompile
