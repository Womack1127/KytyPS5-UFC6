// dispatchbench: general Vulkan 1.3 compute-shader verification & benchmark harness
// for KytyPS5 RDNA2-to-SPIR-V translations vs hand-written GLSL replacements.
//
// Usage:
//   dispatchbench <a.spv> <b.spv> <dump dir> <hash> <n>
//                 [--config x.json] [--log path] [--runs 11] [--groups XxYxZ] [--seed 5]
//
// Build (Windows + clang-cl):
//   clang-cl /nologo /O2 /std:c++20 /EHsc -I <Vulkan-Headers>\include dispatchbench.cpp /Fe:dispatchbench.exe
//
// Exit codes:
//   0 = MATCH (within config tolerances, deterministic A/A & B/B unless allowed)
//   2 = MISMATCH
//   1 = setup / I/O / Vulkan / interface error

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

// ============================================================================
// Vulkan raw function loader (matches existing Kyty harnesses)
// ============================================================================
#define FN(x) static PFN_##x x;
#define VKFNS                                                                                                   \
	FN(vkCreateDevice) FN(vkEnumeratePhysicalDevices) FN(vkGetPhysicalDeviceProperties)                         \
	FN(vkGetPhysicalDeviceMemoryProperties) FN(vkGetPhysicalDeviceQueueFamilyProperties) FN(vkGetDeviceQueue)   \
	FN(vkEnumerateDeviceExtensionProperties) FN(vkGetPhysicalDeviceFeatures2)                                   \
	FN(vkCreateBuffer) FN(vkGetBufferMemoryRequirements) FN(vkAllocateMemory) FN(vkBindBufferMemory)            \
	FN(vkMapMemory) FN(vkCreateImage) FN(vkGetImageMemoryRequirements) FN(vkBindImageMemory)                    \
	FN(vkCreateImageView) FN(vkCreateSampler) FN(vkCreateDescriptorSetLayout) FN(vkCreatePipelineLayout)        \
	FN(vkCreateShaderModule) FN(vkCreateComputePipelines) FN(vkCreateDescriptorPool)                            \
	FN(vkAllocateDescriptorSets) FN(vkUpdateDescriptorSets) FN(vkCreateCommandPool)                             \
	FN(vkAllocateCommandBuffers) FN(vkBeginCommandBuffer) FN(vkEndCommandBuffer) FN(vkQueueSubmit)              \
	FN(vkQueueWaitIdle) FN(vkCmdBindPipeline) FN(vkCmdBindDescriptorSets) FN(vkCmdPushConstants)                \
	FN(vkCmdDispatch) FN(vkCmdPipelineBarrier) FN(vkCmdCopyBufferToImage) FN(vkCmdFillBuffer)                   \
	FN(vkCmdCopyBuffer) FN(vkCreateQueryPool) FN(vkCmdResetQueryPool) FN(vkCmdWriteTimestamp)                   \
	FN(vkGetQueryPoolResults) FN(vkResetCommandBuffer)                                                          \
	FN(vkGetPipelineExecutablePropertiesKHR) FN(vkGetPipelineExecutableStatisticsKHR)                           \
	FN(vkGetBufferDeviceAddress) FN(vkCmdClearColorImage) FN(vkCmdCopyImageToBuffer)
VKFNS
static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkCreateInstance      pvkCreateInstance;

#define CHECK(x)                                                                    \
	do {                                                                            \
		VkResult r_ = (x);                                                          \
		if (r_ != VK_SUCCESS) {                                                     \
			std::fprintf(stderr, "%s failed: %d (line %d)\n", #x, (int)r_, __LINE__); \
			std::exit(1);                                                           \
		}                                                                           \
	} while (0)

static VkDevice                         dev;
static VkPhysicalDevice                 phys;
static VkQueue                          queue;
static VkCommandBuffer                  cmd;
static VkPhysicalDeviceMemoryProperties memprops;

static uint32_t MemType(uint32_t bits, VkMemoryPropertyFlags want) {
	for (uint32_t i = 0; i < memprops.memoryTypeCount; i++) {
		if ((bits & (1u << i)) && (memprops.memoryTypes[i].propertyFlags & want) == want) return i;
	}
	std::fprintf(stderr, "no suitable Vulkan memory type (bits=0x%x want=0x%x)\n", bits, want);
	std::exit(1);
}

struct Buf {
	VkBuffer buf  = VK_NULL_HANDLE;
	void*    map  = nullptr;
	size_t   size = 0;
	uint64_t addr = 0;
};

static Buf MakeBuf(size_t size, bool host, bool bda = false) {
	Buf                b {};
	VkBufferCreateInfo ci {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	ci.size  = std::max<size_t>(size, 16);
	ci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
	           VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
	           (bda ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0u);
	CHECK(vkCreateBuffer(dev, &ci, nullptr, &b.buf));
	VkMemoryRequirements mr {};
	vkGetBufferMemoryRequirements(dev, b.buf, &mr);
	VkMemoryAllocateFlagsInfo flags {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
	flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
	VkMemoryAllocateInfo ai {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.pNext           = bda ? &flags : nullptr;
	ai.allocationSize  = mr.size;
	ai.memoryTypeIndex = MemType(mr.memoryTypeBits,
	                             host ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
	                                  : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	VkDeviceMemory mem = VK_NULL_HANDLE;
	CHECK(vkAllocateMemory(dev, &ai, nullptr, &mem));
	CHECK(vkBindBufferMemory(dev, b.buf, mem, 0));
	if (host) CHECK(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &b.map));
	b.size = ci.size;
	if (bda) {
		VkBufferDeviceAddressInfo dai {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
		dai.buffer = b.buf;
		b.addr     = vkGetBufferDeviceAddress(dev, &dai);
	}
	return b;
}

static void Begin() {
	vkResetCommandBuffer(cmd, 0);
	VkCommandBufferBeginInfo bi {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	CHECK(vkBeginCommandBuffer(cmd, &bi));
}

static void Submit() {
	CHECK(vkEndCommandBuffer(cmd));
	VkSubmitInfo si {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	si.commandBufferCount = 1;
	si.pCommandBuffers    = &cmd;
	CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
	CHECK(vkQueueWaitIdle(queue));
}

static void Barrier() {
	VkMemoryBarrier mb {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
	mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0,
	                     nullptr, 0, nullptr);
}

// ============================================================================
// Float / Half / Bit Helpers
// ============================================================================
static float F32(uint32_t u) {
	float f;
	std::memcpy(&f, &u, 4);
	return f;
}

static uint32_t U32(float f) {
	uint32_t u;
	std::memcpy(&u, &f, 4);
	return u;
}

static bool IsNanF32(uint32_t u) {
	return (u & 0x7fffffffu) > 0x7f800000u;
}

static bool IsNanF16(uint16_t h) {
	return (h & 0x7fffu) > 0x7c00u;
}

static uint32_t F32ToOrdered(uint32_t u) {
	return (u & 0x80000000u) ? ~u : (u | 0x80000000u);
}

static uint64_t UlpDiffF32(uint32_t a, uint32_t b) {
	if (((a | b) & 0x7fffffffu) == 0u) return 0; // +0.0 vs -0.0
	const uint32_t oa = F32ToOrdered(a);
	const uint32_t ob = F32ToOrdered(b);
	return oa > ob ? uint64_t(oa - ob) : uint64_t(ob - oa);
}

static uint16_t F16ToOrdered(uint16_t h) {
	return (h & 0x8000u) ? uint16_t(~h) : uint16_t(h | 0x8000u);
}

static uint64_t UlpDiffF16(uint16_t a, uint16_t b) {
	if (((a | b) & 0x7fffu) == 0u) return 0;
	const uint16_t oa = F16ToOrdered(a);
	const uint16_t ob = F16ToOrdered(b);
	return oa > ob ? uint64_t(oa - ob) : uint64_t(ob - oa);
}

// Matches lightbench.cpp's ToHalf exactly for identical synthetic texture data.
static uint16_t ToHalf(float f) {
	uint32_t u = U32(f), s = (u >> 16) & 0x8000u;
	int      e = int((u >> 23) & 255) - 127 + 15;
	uint32_t m = u & 0x7fffffu;
	if (e <= 0) return uint16_t(s);
	if (e >= 31) return uint16_t(s | 0x7c00u);
	return uint16_t(s | (uint32_t(e) << 10) | (m >> 13));
}

static float FromHalf(uint16_t h) {
	const uint32_t s = (h >> 15) & 1u, e = (h >> 10) & 31u, m = h & 1023u;
	float          v = e == 0  ? std::ldexp(float(m), -24)
	                 : e == 31 ? (m ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity())
	                           : std::ldexp(float(m | 1024u), int(e) - 25);
	return s ? -v : v;
}

static std::string ToLower(std::string s) {
	for (char& c: s) c = char(std::tolower(static_cast<unsigned char>(c)));
	return s;
}

static uint64_t ParseUintAuto(const std::string& s, bool* ok = nullptr) {
	if (s.empty()) {
		if (ok) *ok = false;
		return 0;
	}
	char* end = nullptr;
	int   base = 10;
	const char* p = s.c_str();
	while (*p && std::isspace(static_cast<unsigned char>(*p))) p++;
	if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) base = 16;
	else {
		for (const char* q = p; *q; q++) {
			if ((*q >= 'a' && *q <= 'f') || (*q >= 'A' && *q <= 'F')) {
				base = 16;
				break;
			}
		}
	}
	uint64_t v = std::strtoull(p, &end, base);
	if (ok) *ok = (end != p);
	return v;
}

// ============================================================================
// Tiny Self-Contained JSON Parser (RFC 8259, zero dependencies)
// ============================================================================
struct JsonVal {
	enum Type { Null, Bool, Number, String, Array, Object } type = Null;
	bool                           b = false;
	double                         n = 0.0;
	std::string                    s;
	std::vector<JsonVal>           a;
	std::map<std::string, JsonVal> o;

	bool is_null() const { return type == Null; }
	bool is_bool() const { return type == Bool; }
	bool is_num() const { return type == Number; }
	bool is_str() const { return type == String; }
	bool is_arr() const { return type == Array; }
	bool is_obj() const { return type == Object; }

	const JsonVal* get(const std::string& k) const {
		if (type != Object) return nullptr;
		auto it = o.find(k);
		return it == o.end() ? nullptr : &it->second;
	}
	bool has(const std::string& k) const { return get(k) != nullptr; }

	bool as_bool(bool def = false) const { return type == Bool ? b : def; }
	double as_double(double def = 0.0) const { return type == Number ? n : def; }
	int64_t as_i64(int64_t def = 0) const {
		if (type == Number) return static_cast<int64_t>(n);
		if (type == String) {
			bool ok = false;
			uint64_t v = ParseUintAuto(s, &ok);
			return ok ? static_cast<int64_t>(v) : def;
		}
		return def;
	}
	uint64_t as_u64(uint64_t def = 0) const {
		if (type == Number) return n < 0 ? def : static_cast<uint64_t>(n);
		if (type == String) {
			bool ok = false;
			uint64_t v = ParseUintAuto(s, &ok);
			return ok ? v : def;
		}
		return def;
	}
	std::string as_str(const std::string& def = "") const { return type == String ? s : def; }
};

class JsonParser {
	const std::string& src_;
	size_t             pos_  = 0;
	int                line_ = 1;

	void SkipWs() {
		while (pos_ < src_.size()) {
			char c = src_[pos_];
			if (c == ' ' || c == '\t' || c == '\r') {
				pos_++;
			} else if (c == '\n') {
				pos_++;
				line_++;
			} else if (c == '/' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '/') {
				while (pos_ < src_.size() && src_[pos_] != '\n') pos_++;
			} else {
				break;
			}
		}
	}

	[[noreturn]] void Fail(const std::string& msg) const {
		std::fprintf(stderr, "JSON parse error (line %d): %s\n", line_, msg.c_str());
		std::exit(1);
	}

	std::string ParseString() {
		if (pos_ >= src_.size() || src_[pos_] != '"') Fail("expected '\"'");
		pos_++;
		std::string out;
		while (pos_ < src_.size()) {
			char c = src_[pos_++];
			if (c == '"') return out;
			if (c == '\\') {
				if (pos_ >= src_.size()) Fail("unterminated escape");
				char e = src_[pos_++];
				switch (e) {
					case '"': out.push_back('"'); break;
					case '\\': out.push_back('\\'); break;
					case '/': out.push_back('/'); break;
					case 'b': out.push_back('\b'); break;
					case 'f': out.push_back('\f'); break;
					case 'n': out.push_back('\n'); break;
					case 'r': out.push_back('\r'); break;
					case 't': out.push_back('\t'); break;
					case 'u': {
						if (pos_ + 4 > src_.size()) Fail("short \\u escape");
						unsigned cp = 0;
						for (int i = 0; i < 4; i++) {
							char h = src_[pos_++];
							cp <<= 4;
							if (h >= '0' && h <= '9') cp |= unsigned(h - '0');
							else if (h >= 'a' && h <= 'f') cp |= unsigned(h - 'a' + 10);
							else if (h >= 'A' && h <= 'F') cp |= unsigned(h - 'A' + 10);
							else Fail("bad hex in \\u escape");
						}
						if (cp < 0x80) out.push_back(char(cp));
						else out.push_back('?');
						break;
					}
					default: Fail("invalid escape character");
				}
			} else {
				if (c == '\n') line_++;
				out.push_back(c);
			}
		}
		Fail("unterminated string");
	}

	JsonVal ParseNumber() {
		const char* start = src_.c_str() + pos_;
		char*       end   = nullptr;
		double      val   = std::strtod(start, &end);
		if (end == start) Fail("invalid number");
		pos_ = size_t(end - src_.c_str());
		JsonVal j;
		j.type = JsonVal::Number;
		j.n    = val;
		return j;
	}

	JsonVal ParseArray() {
		pos_++; // '['
		JsonVal j;
		j.type = JsonVal::Array;
		SkipWs();
		if (pos_ < src_.size() && src_[pos_] == ']') {
			pos_++;
			return j;
		}
		while (true) {
			SkipWs();
			j.a.push_back(ParseValue());
			SkipWs();
			if (pos_ >= src_.size()) Fail("unterminated array");
			if (src_[pos_] == ',') {
				pos_++;
				continue;
			}
			if (src_[pos_] == ']') {
				pos_++;
				return j;
			}
			Fail("expected ',' or ']' in array");
		}
	}

	JsonVal ParseObject() {
		pos_++; // '{'
		JsonVal j;
		j.type = JsonVal::Object;
		SkipWs();
		if (pos_ < src_.size() && src_[pos_] == '}') {
			pos_++;
			return j;
		}
		while (true) {
			SkipWs();
			std::string key = ParseString();
			SkipWs();
			if (pos_ >= src_.size() || src_[pos_] != ':') Fail("expected ':' after object key");
			pos_++;
			SkipWs();
			j.o[key] = ParseValue();
			SkipWs();
			if (pos_ >= src_.size()) Fail("unterminated object");
			if (src_[pos_] == ',') {
				pos_++;
				continue;
			}
			if (src_[pos_] == '}') {
				pos_++;
				return j;
			}
			Fail("expected ',' or '}' in object");
		}
	}

public:
	explicit JsonParser(const std::string& src) : src_(src) {}

	JsonVal ParseValue() {
		SkipWs();
		if (pos_ >= src_.size()) Fail("unexpected end of JSON");
		char c = src_[pos_];
		if (c == '{') return ParseObject();
		if (c == '[') return ParseArray();
		if (c == '"') {
			JsonVal j;
			j.type = JsonVal::String;
			j.s    = ParseString();
			return j;
		}
		if (c == 't' && src_.compare(pos_, 4, "true") == 0) {
			pos_ += 4;
			JsonVal j;
			j.type = JsonVal::Bool;
			j.b    = true;
			return j;
		}
		if (c == 'f' && src_.compare(pos_, 5, "false") == 0) {
			pos_ += 5;
			JsonVal j;
			j.type = JsonVal::Bool;
			j.b    = false;
			return j;
		}
		if (c == 'n' && src_.compare(pos_, 4, "null") == 0) {
			pos_ += 4;
			return JsonVal {};
		}
		if (c == '-' || (c >= '0' && c <= '9')) return ParseNumber();
		Fail(std::string("unexpected character '") + c + "'");
	}
};

static JsonVal ParseJsonFile(const std::string& path) {
	std::ifstream f(path, std::ios::binary);
	if (!f) {
		std::fprintf(stderr, "cannot open config file: %s\n", path.c_str());
		std::exit(1);
	}
	std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	JsonParser  p(text);
	return p.ParseValue();
}

// ============================================================================
// SPIR-V Module Reflection & Interface Check
// ============================================================================
static std::vector<uint32_t> ReadSpv(const std::string& path) {
	std::ifstream f(path, std::ios::binary);
	if (!f) {
		std::fprintf(stderr, "cannot open SPIR-V file: %s\n", path.c_str());
		std::exit(1);
	}
	std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	if (b.size() < 20 || (b.size() % 4) != 0) {
		std::fprintf(stderr, "invalid SPIR-V size (%zu bytes): %s\n", b.size(), path.c_str());
		std::exit(1);
	}
	std::vector<uint32_t> w(b.size() / 4);
	std::memcpy(w.data(), b.data(), b.size());
	if (w[0] != 0x07230203u) {
		std::fprintf(stderr, "bad SPIR-V magic 0x%08x: %s\n", w[0], path.c_str());
		std::exit(1);
	}
	return w;
}

struct SpvBinding {
	uint32_t         set              = 0;
	uint32_t         binding          = 0;
	VkDescriptorType type             = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	uint32_t         count            = 1;
	bool             is_runtime_array = false;
	bool             non_writable     = false;
	bool             non_readable     = false;
	// Image metadata (valid for SAMPLED_IMAGE / STORAGE_IMAGE / TEXEL_BUFFER)
	bool             is_image         = false;
	uint32_t         img_dim          = 1; // SPIR-V Dim (1=2D)
	uint32_t         img_depth        = 0;
	bool             img_arrayed      = false;
	bool             img_ms           = false;
	uint32_t         img_sampled      = 0; // 1=sampled, 2=storage
	uint32_t         img_format       = 0; // SPIR-V ImageFormat
	char             img_sampled_type = 'f'; // 'f', 'u', 'i'
	std::string      name;
};

struct SpvModuleInfo {
	uint32_t                version_major = 0;
	uint32_t                version_minor = 0;
	std::string             entry_name    = "main";
	uint32_t                local_size[3] = {1, 1, 1};
	bool                    has_local_size = false;
	uint32_t                push_const_bytes = 0;
	bool                    uses_bda      = false;
	std::set<uint32_t>      capabilities;
	std::vector<SpvBinding> bindings;
};

static const char* DescTypeName(VkDescriptorType t) {
	switch (t) {
		case VK_DESCRIPTOR_TYPE_SAMPLER: return "SAMPLER";
		case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: return "COMBINED_IMAGE_SAMPLER";
		case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: return "SAMPLED_IMAGE";
		case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: return "STORAGE_IMAGE";
		case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: return "UNIFORM_TEXEL_BUFFER";
		case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: return "STORAGE_TEXEL_BUFFER";
		case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: return "UNIFORM_BUFFER";
		case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: return "STORAGE_BUFFER";
		default: return "OTHER";
	}
}

static const char* SpvDimName(uint32_t dim) {
	switch (dim) {
		case 0: return "1D";
		case 1: return "2D";
		case 2: return "3D";
		case 3: return "Cube";
		case 4: return "Rect";
		case 5: return "Buffer";
		case 6: return "SubpassData";
		default: return "?";
	}
}

static const char* SpvImageFormatName(uint32_t fmt) {
	switch (fmt) {
		case 0: return "Unknown";
		case 1: return "Rgba32f";
		case 2: return "Rgba16f";
		case 3: return "R32f";
		case 4: return "Rgba8";
		case 5: return "Rgba8Snorm";
		case 6: return "Rg32f";
		case 7: return "Rg16f";
		case 8: return "R11fG11fB10f";
		case 9: return "R16f";
		case 10: return "Rgba16";
		case 11: return "Rgb10A2";
		case 12: return "Rg16";
		case 13: return "Rg8";
		case 14: return "R16";
		case 15: return "R8";
		case 21: return "Rgba32i";
		case 22: return "Rgba16i";
		case 23: return "Rgba8i";
		case 24: return "R32i";
		case 30: return "Rgba32ui";
		case 31: return "Rgba16ui";
		case 32: return "Rgba8ui";
		case 33: return "R32ui";
		case 34: return "Rgb10a2ui";
		case 35: return "Rg32ui";
		case 36: return "Rg16ui";
		case 37: return "Rg8ui";
		case 38: return "R16ui";
		case 39: return "R8ui";
		default: return "Other";
	}
}

static SpvModuleInfo ParseSpirv(const std::vector<uint32_t>& words, const std::string& label) {
	SpvModuleInfo info {};
	info.version_major = (words[1] >> 16) & 0xffu;
	info.version_minor = (words[1] >> 8) & 0xffu;

	struct TypeInfo {
		enum Kind { Unknown, Int, Float, Vector, Matrix, Image, Sampler, SampledImage, Array, RuntimeArray, Struct, Pointer } kind = Unknown;
		uint32_t              width = 0;
		uint32_t              signedness = 0;
		uint32_t              elem_type = 0;
		uint32_t              count = 0; // vector/matrix/array length ID
		uint32_t              storage_class = 0;
		uint32_t              pointee_type = 0;
		// Image fields
		uint32_t              img_sampled_type_id = 0;
		uint32_t              img_dim = 0, img_depth = 0, img_arrayed = 0, img_ms = 0, img_sampled = 0, img_format = 0;
		std::vector<uint32_t> members;
	};
	struct VarInfo {
		uint32_t type_id = 0;
		uint32_t storage_class = 0;
	};

	std::map<uint32_t, TypeInfo>                            types;
	std::map<uint32_t, uint64_t>                            consts;
	std::map<uint32_t, VarInfo>                             vars;
	std::map<uint32_t, std::string>                         names;
	std::map<uint32_t, uint32_t>                            dec_set;
	std::map<uint32_t, uint32_t>                            dec_binding;
	std::set<uint32_t>                                      dec_non_writable;
	std::set<uint32_t>                                      dec_non_readable;
	std::set<uint32_t>                                      dec_buffer_block;
	std::map<uint32_t, uint32_t>                            dec_array_stride;
	std::map<std::pair<uint32_t, uint32_t>, uint32_t>       member_offset;

	size_t idx = 5;
	while (idx < words.size()) {
		const uint32_t header = words[idx];
		const uint32_t wc     = header >> 16;
		const uint32_t op     = header & 0xffffu;
		if (wc == 0 || idx + wc > words.size()) {
			std::fprintf(stderr, "malformed SPIR-V instruction in %s at word %zu\n", label.c_str(), idx);
			std::exit(1);
		}
		const uint32_t* ops = words.data() + idx + 1;
		const uint32_t  n   = wc - 1;

		switch (op) {
			case 17: // OpCapability
				if (n >= 1) {
					info.capabilities.insert(ops[0]);
					if (ops[0] == 5347u) info.uses_bda = true; // PhysicalStorageBufferAddresses
				}
				break;
			case 14: // OpMemoryModel
				if (n >= 1 && ops[0] == 5348u) info.uses_bda = true; // PhysicalStorageBuffer64
				break;
			case 15: // OpEntryPoint
				if (n >= 3 && ops[0] == 5u) { // GLCompute
					std::string ename;
					const char* raw = reinterpret_cast<const char*>(ops + 2);
					const size_t maxb = size_t(n - 2) * 4;
					for (size_t k = 0; k < maxb && raw[k] != '\0'; k++) ename.push_back(raw[k]);
					if (!ename.empty()) info.entry_name = ename;
				}
				break;
			case 16: // OpExecutionMode
				if (n >= 5 && ops[1] == 17u) { // LocalSize
					info.local_size[0]  = ops[2];
					info.local_size[1]  = ops[3];
					info.local_size[2]  = ops[4];
					info.has_local_size = true;
				}
				break;
			case 5: // OpName
				if (n >= 2) {
					std::string nm;
					const char* raw  = reinterpret_cast<const char*>(ops + 1);
					const size_t maxb = size_t(n - 1) * 4;
					for (size_t k = 0; k < maxb && raw[k] != '\0'; k++) nm.push_back(raw[k]);
					names[ops[0]] = nm;
				}
				break;
			case 71: // OpDecorate
				if (n >= 2) {
					const uint32_t target = ops[0], dec = ops[1];
					if (dec == 34u && n >= 3) dec_set[target] = ops[2];
					else if (dec == 33u && n >= 3) dec_binding[target] = ops[2];
					else if (dec == 24u) dec_non_writable.insert(target);
					else if (dec == 25u) dec_non_readable.insert(target);
					else if (dec == 3u) dec_buffer_block.insert(target);
					else if (dec == 6u && n >= 3) dec_array_stride[target] = ops[2];
				}
				break;
			case 72: // OpMemberDecorate
				if (n >= 4 && ops[2] == 35u) { // Offset
					member_offset[{ops[0], ops[1]}] = ops[3];
				}
				break;
			case 21: // OpTypeInt
				if (n >= 3) {
					TypeInfo t;
					t.kind       = TypeInfo::Int;
					t.width      = ops[1];
					t.signedness = ops[2];
					types[ops[0]] = t;
				}
				break;
			case 22: // OpTypeFloat
				if (n >= 2) {
					TypeInfo t;
					t.kind       = TypeInfo::Float;
					t.width      = ops[1];
					types[ops[0]] = t;
				}
				break;
			case 23: // OpTypeVector
				if (n >= 3) {
					TypeInfo t;
					t.kind       = TypeInfo::Vector;
					t.elem_type  = ops[1];
					t.count      = ops[2];
					types[ops[0]] = t;
				}
				break;
			case 24: // OpTypeMatrix
				if (n >= 3) {
					TypeInfo t;
					t.kind       = TypeInfo::Matrix;
					t.elem_type  = ops[1];
					t.count      = ops[2];
					types[ops[0]] = t;
				}
				break;
			case 25: // OpTypeImage
				if (n >= 8) {
					TypeInfo t;
					t.kind                = TypeInfo::Image;
					t.img_sampled_type_id = ops[1];
					t.img_dim             = ops[2];
					t.img_depth           = ops[3];
					t.img_arrayed         = ops[4];
					t.img_ms              = ops[5];
					t.img_sampled         = ops[6];
					t.img_format          = ops[7];
					types[ops[0]]         = t;
				}
				break;
			case 26: // OpTypeSampler
				if (n >= 1) {
					TypeInfo t;
					t.kind        = TypeInfo::Sampler;
					types[ops[0]] = t;
				}
				break;
			case 27: // OpTypeSampledImage
				if (n >= 2) {
					TypeInfo t;
					t.kind        = TypeInfo::SampledImage;
					t.elem_type   = ops[1];
					types[ops[0]] = t;
				}
				break;
			case 28: // OpTypeArray
				if (n >= 3) {
					TypeInfo t;
					t.kind        = TypeInfo::Array;
					t.elem_type   = ops[1];
					t.count       = ops[2]; // constant ID
					types[ops[0]] = t;
				}
				break;
			case 29: // OpTypeRuntimeArray
				if (n >= 2) {
					TypeInfo t;
					t.kind        = TypeInfo::RuntimeArray;
					t.elem_type   = ops[1];
					types[ops[0]] = t;
				}
				break;
			case 30: // OpTypeStruct
				if (n >= 1) {
					TypeInfo t;
					t.kind = TypeInfo::Struct;
					for (uint32_t k = 1; k < n; k++) t.members.push_back(ops[k]);
					types[ops[0]] = t;
				}
				break;
			case 32: // OpTypePointer
				if (n >= 3) {
					TypeInfo t;
					t.kind          = TypeInfo::Pointer;
					t.storage_class = ops[1];
					t.pointee_type  = ops[2];
					types[ops[0]]   = t;
					if (t.storage_class == 5349u) info.uses_bda = true; // PhysicalStorageBuffer
				}
				break;
			case 43: // OpConstant
				if (n >= 3) {
					uint64_t val = ops[2];
					if (n >= 4) val |= (uint64_t(ops[3]) << 32);
					consts[ops[1]] = val;
				}
				break;
			case 59: // OpVariable
				if (n >= 3) {
					vars[ops[1]] = {ops[0], ops[2]};
					if (ops[2] == 5349u) info.uses_bda = true;
				}
				break;
			default: break;
		}
		idx += wc;
	}

	// Recursive type byte size calculator (for PushConstant blocks)
	auto calcSize = [&](auto&& self, uint32_t tid) -> uint32_t {
		auto it = types.find(tid);
		if (it == types.end()) return 0;
		const TypeInfo& t = it->second;
		switch (t.kind) {
			case TypeInfo::Int:
			case TypeInfo::Float: return t.width / 8;
			case TypeInfo::Vector: return self(self, t.elem_type) * t.count;
			case TypeInfo::Matrix: return self(self, t.elem_type) * t.count;
			case TypeInfo::Array: {
				uint32_t stride = dec_array_stride.count(tid) ? dec_array_stride[tid] : self(self, t.elem_type);
				uint64_t len    = consts.count(t.count) ? consts[t.count] : 0;
				return uint32_t(stride * len);
			}
			case TypeInfo::Struct: {
				uint32_t max_end = 0;
				for (uint32_t m = 0; m < t.members.size(); m++) {
					uint32_t off = member_offset.count({tid, m}) ? member_offset[{tid, m}] : max_end;
					uint32_t sz  = self(self, t.members[m]);
					max_end      = std::max(max_end, off + sz);
				}
				return max_end;
			}
			default: return 0;
		}
	};

	for (const auto& [vid, v]: vars) {
		auto pit = types.find(v.type_id);
		if (pit == types.end() || pit->second.kind != TypeInfo::Pointer) continue;
		uint32_t base_tid = pit->second.pointee_type;

		if (v.storage_class == 9u) { // PushConstant
			info.push_const_bytes = std::max(info.push_const_bytes, calcSize(calcSize, base_tid));
			continue;
		}
		if (!dec_binding.count(vid)) continue;

		SpvBinding b {};
		b.set          = dec_set.count(vid) ? dec_set[vid] : 0u;
		b.binding      = dec_binding[vid];
		b.non_writable = dec_non_writable.count(vid) > 0;
		b.non_readable = dec_non_readable.count(vid) > 0;
		b.name         = names.count(vid) ? names[vid] : "";

		// Unwrap array / runtime array
		if (types.count(base_tid)) {
			const TypeInfo& bt = types[base_tid];
			if (bt.kind == TypeInfo::Array) {
				b.count  = consts.count(bt.count) ? uint32_t(consts[bt.count]) : 1u;
				base_tid = bt.elem_type;
			} else if (bt.kind == TypeInfo::RuntimeArray) {
				b.is_runtime_array = true;
				b.count            = 1;
				base_tid           = bt.elem_type;
			}
		}

		if (v.storage_class == 12u) { // StorageBuffer
			b.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		} else if (v.storage_class == 2u) { // Uniform
			b.type = dec_buffer_block.count(base_tid) ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
			                                          : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		} else if (v.storage_class == 0u) { // UniformConstant
			if (!types.count(base_tid)) continue;
			const TypeInfo& et = types[base_tid];
			if (et.kind == TypeInfo::Sampler) {
				b.type = VK_DESCRIPTOR_TYPE_SAMPLER;
			} else if (et.kind == TypeInfo::SampledImage) {
				b.type     = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				b.is_image = true;
				if (types.count(et.elem_type)) {
					const TypeInfo& it = types[et.elem_type];
					b.img_dim          = it.img_dim;
					b.img_depth        = it.img_depth;
					b.img_arrayed      = it.img_arrayed != 0;
					b.img_ms           = it.img_ms != 0;
					b.img_sampled      = it.img_sampled;
					b.img_format       = it.img_format;
					if (types.count(it.img_sampled_type_id)) {
						const TypeInfo& st = types[it.img_sampled_type_id];
						b.img_sampled_type = (st.kind == TypeInfo::Float) ? 'f' : (st.signedness ? 'i' : 'u');
					}
				}
			} else if (et.kind == TypeInfo::Image) {
				b.is_image    = true;
				b.img_dim     = et.img_dim;
				b.img_depth   = et.img_depth;
				b.img_arrayed = et.img_arrayed != 0;
				b.img_ms      = et.img_ms != 0;
				b.img_sampled = et.img_sampled;
				b.img_format  = et.img_format;
				if (types.count(et.img_sampled_type_id)) {
					const TypeInfo& st = types[et.img_sampled_type_id];
					b.img_sampled_type = (st.kind == TypeInfo::Float) ? 'f' : (st.signedness ? 'i' : 'u');
				}
				if (et.img_dim == 5u) { // Buffer
					b.type = (et.img_sampled == 2u) ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER
					                                : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
				} else {
					b.type = (et.img_sampled == 2u) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
					                                : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
				}
			} else {
				continue;
			}
		} else {
			continue;
		}
		info.bindings.push_back(b);
	}

	std::sort(info.bindings.begin(), info.bindings.end(), [](const SpvBinding& x, const SpvBinding& y) {
		return std::tie(x.set, x.binding) < std::tie(y.set, y.binding);
	});
	return info;
}

static std::vector<SpvBinding> CheckAndMergeInterfaces(const SpvModuleInfo& a, const SpvModuleInfo& b) {
	std::printf("=== SPIR-V Interface Check ===\n");
	std::printf("A: SPIR-V %u.%u, entry='%s', LocalSize=(%u,%u,%u), push=%u B, BDA=%s, bindings=%zu\n",
	            a.version_major, a.version_minor, a.entry_name.c_str(), a.local_size[0], a.local_size[1],
	            a.local_size[2], a.push_const_bytes, a.uses_bda ? "yes" : "no", a.bindings.size());
	std::printf("B: SPIR-V %u.%u, entry='%s', LocalSize=(%u,%u,%u), push=%u B, BDA=%s, bindings=%zu\n",
	            b.version_major, b.version_minor, b.entry_name.c_str(), b.local_size[0], b.local_size[1],
	            b.local_size[2], b.push_const_bytes, b.uses_bda ? "yes" : "no", b.bindings.size());

	if (a.local_size[0] != b.local_size[0] || a.local_size[1] != b.local_size[1] || a.local_size[2] != b.local_size[2]) {
		std::printf("  [NOTE] LocalSize differs: A=(%u,%u,%u) vs B=(%u,%u,%u)\n",
		            a.local_size[0], a.local_size[1], a.local_size[2],
		            b.local_size[0], b.local_size[1], b.local_size[2]);
	}
	if (a.push_const_bytes != b.push_const_bytes) {
		std::printf("  [NOTE] PushConstant block size differs: A=%u B vs B=%u B\n", a.push_const_bytes, b.push_const_bytes);
	}
	if (a.uses_bda != b.uses_bda) {
		std::printf("  [NOTE] PhysicalStorageBuffer/BDA usage differs: A=%s vs B=%s\n",
		            a.uses_bda ? "yes" : "no", b.uses_bda ? "yes" : "no");
	}

	std::map<std::pair<uint32_t, uint32_t>, SpvBinding> mapA, mapB;
	std::set<std::pair<uint32_t, uint32_t>>             keys;
	for (const auto& x: a.bindings) {
		mapA[{x.set, x.binding}] = x;
		keys.insert({x.set, x.binding});
	}
	for (const auto& x: b.bindings) {
		mapB[{x.set, x.binding}] = x;
		keys.insert({x.set, x.binding});
	}

	std::vector<SpvBinding> merged;
	int                     diffs = 0;
	for (const auto& key: keys) {
		const bool hasA = mapA.count(key) > 0;
		const bool hasB = mapB.count(key) > 0;
		auto descStr = [](const SpvBinding& x) {
			std::string s = std::string(DescTypeName(x.type)) + "[" + std::to_string(x.count) +
			                (x.is_runtime_array ? "+" : "") + "]";
			if (x.is_image) {
				s += " (" + std::string(SpvDimName(x.img_dim)) + (x.img_arrayed ? "Array" : "") + ", " +
				     x.img_sampled_type + ", " + SpvImageFormatName(x.img_format) + ")";
			}
			if (x.non_writable) s += " readonly";
			if (!x.name.empty()) s += " '" + x.name + "'";
			return s;
		};
		if (hasA && !hasB) {
			std::printf("  set=%u binding=%-2u : ONLY IN A -> %s\n", key.first, key.second, descStr(mapA[key]).c_str());
			merged.push_back(mapA[key]);
			diffs++;
		} else if (!hasA && hasB) {
			std::printf("  set=%u binding=%-2u : ONLY IN B -> %s\n", key.first, key.second, descStr(mapB[key]).c_str());
			merged.push_back(mapB[key]);
			diffs++;
		} else {
			const SpvBinding& xa = mapA[key];
			const SpvBinding& xb = mapB[key];
			if (xa.type != xb.type) {
				std::fprintf(stderr, "ERROR: set=%u binding=%u descriptor type mismatch: A=%s vs B=%s\n",
				             key.first, key.second, DescTypeName(xa.type), DescTypeName(xb.type));
				std::exit(1);
			}
			SpvBinding u      = xa;
			u.count           = std::max(xa.count, xb.count);
			u.non_writable    = xa.non_writable && xb.non_writable;
			u.is_runtime_array = xa.is_runtime_array || xb.is_runtime_array;
			bool minor_diff   = (xa.count != xb.count) || (xa.is_image && (xa.img_dim != xb.img_dim || xa.img_arrayed != xb.img_arrayed));
			if (minor_diff) {
				std::printf("  set=%u binding=%-2u : DIFFERS  A=%s | B=%s\n",
				            key.first, key.second, descStr(xa).c_str(), descStr(xb).c_str());
				diffs++;
			} else {
				std::printf("  set=%u binding=%-2u : MATCH    %s\n", key.first, key.second, descStr(u).c_str());
			}
			merged.push_back(u);
		}
	}
	if (diffs == 0) std::printf("Interface check: A and B bindings match.\n");
	else std::printf("Interface check: %d binding difference(s) noted; unified layout built.\n", diffs);
	return merged;
}

// ============================================================================
// Capture Log & Push-Words Parser
// ============================================================================
struct CaptureBufferMeta {
	uint32_t index   = 0;
	bool     scalar  = false;
	bool     written = false;
	uint64_t base    = 0;
	uint64_t size    = 0;
};

struct CaptureLog {
	std::string                       full_hash;
	std::string                       log_path;
	bool                              found_dispatch = false;
	bool                              found_push     = false;
	uint32_t                          groups[3]      = {0, 0, 0};
	uint32_t                          num_buffers    = 0;
	std::map<uint32_t, CaptureBufferMeta> buffers;
	uint32_t                          push_words[32] {};
};

static bool ParseGroupsTriple(const char* p, uint32_t out[3]) {
	unsigned x = 0, y = 1, z = 1;
	int      c = std::sscanf(p, "%ux%ux%u", &x, &y, &z);
	if (c >= 1 && x > 0) {
		out[0] = x;
		out[1] = (c >= 2 && y > 0) ? y : 1u;
		out[2] = (c >= 3 && z > 0) ? z : 1u;
		return true;
	}
	return false;
}

static bool ParseLogFile(const std::string& path, const std::string& hash_prefix, uint32_t disp, CaptureLog& out) {
	std::ifstream f(path, std::ios::binary);
	if (!f) return false;
	const std::string hlow = ToLower(hash_prefix);
	const std::string disp_tok = " #" + std::to_string(disp);

	std::string line;
	bool        in_block = false;
	while (std::getline(f, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		const std::string llow = ToLower(line);

		// Check push-words line: "push-words: cs <hash> #<n>: w0 w1 ..."
		if (auto at = llow.find("push-words: cs "); at != std::string::npos) {
			const size_t hstart = at + 15;
			if (llow.compare(hstart, hlow.size(), hlow) == 0) {
				const size_t sp = llow.find(' ', hstart);
				if (sp != std::string::npos) {
					const std::string hfull = llow.substr(hstart, sp - hstart);
					const std::string want  = " #" + std::to_string(disp) + ":";
					if (llow.compare(sp, want.size(), want) == 0) {
						const char* p = line.c_str() + sp + want.size();
						for (int i = 0; i < 32; i++) {
							char* end = nullptr;
							out.push_words[i] = uint32_t(std::strtoul(p, &end, 16));
							if (end == p) break;
							p = end;
						}
						out.found_push = true;
						if (out.full_hash.empty()) out.full_hash = hfull;
					}
				}
			}
			in_block = false;
			continue;
		}

		// Check dispatch-inputs header: "dispatch-inputs: cs <hash> #<n> buffers=<N> ..."
		if (auto at = llow.find("dispatch-inputs: cs "); at != std::string::npos) {
			in_block = false;
			const size_t hstart = at + 20;
			if (llow.compare(hstart, hlow.size(), hlow) == 0) {
				const size_t sp = llow.find(' ', hstart);
				if (sp != std::string::npos) {
					const std::string hfull = llow.substr(hstart, sp - hstart);
					const std::string want  = " #" + std::to_string(disp) + " ";
					if (llow.compare(sp, want.size(), want) == 0) {
						in_block          = true;
						out.found_dispatch = true;
						if (out.full_hash.empty()) out.full_hash = hfull;
						if (auto bp = llow.find("buffers=", sp); bp != std::string::npos) {
							out.num_buffers = uint32_t(std::strtoul(line.c_str() + bp + 8, nullptr, 10));
						}
					}
				}
			}
			continue;
		}

		if (in_block) {
			if (llow.find("groups=") != std::string::npos) {
				// Prefer gpu= (indirect dispatch count written by GPU) when present and non-zero
				uint32_t g[3] = {0, 0, 0};
				bool     got  = false;
				if (auto gp = llow.find("gpu="); gp != std::string::npos) {
					got = ParseGroupsTriple(line.c_str() + gp + 4, g);
				}
				if (!got) {
					auto gp = llow.find("groups=");
					got     = ParseGroupsTriple(line.c_str() + gp + 7, g);
				}
				if (got) {
					out.groups[0] = g[0];
					out.groups[1] = g[1];
					out.groups[2] = g[2];
				}
			} else if (llow.find("  buffer ") != std::string::npos && llow.find("written=") != std::string::npos) {
				CaptureBufferMeta m {};
				auto bp   = llow.find("buffer ");
				m.index   = uint32_t(std::strtoul(line.c_str() + bp + 7, nullptr, 10));
				if (auto p = llow.find("scalar="); p != std::string::npos) m.scalar = (line[p + 7] == '1');
				if (auto p = llow.find("written="); p != std::string::npos) m.written = (line[p + 8] == '1');
				if (auto p = llow.find("base="); p != std::string::npos) m.base = std::strtoull(line.c_str() + p + 5, nullptr, 0);
				if (auto p = llow.find("size="); p != std::string::npos) m.size = std::strtoull(line.c_str() + p + 5, nullptr, 0);
				out.buffers[m.index] = m;
			} else if (llow.find("flattened:") != std::string::npos) {
				in_block = false;
			}
		}
	}

	if (out.found_dispatch || out.found_push) {
		out.log_path = path;
		return true;
	}
	return false;
}

static bool DiscoverCaptureLog(const fs::path& dump_dir, const std::string& hash_prefix, uint32_t disp, CaptureLog& out) {
	std::vector<fs::path> candidates;
	auto scanDir = [&](const fs::path& dir) {
		std::error_code ec;
		if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return;
		for (const auto& entry: fs::directory_iterator(dir, ec)) {
			if (!entry.is_regular_file(ec)) continue;
			std::string ext = ToLower(entry.path().extension().string());
			if (ext == ".txt" || ext == ".log") candidates.push_back(entry.path());
		}
	};
	// Absolute, so a relative dump folder ("dumps") still scans its parent.
	const fs::path abs_dir = fs::absolute(dump_dir);
	scanDir(abs_dir);
	if (abs_dir.has_parent_path()) scanDir(abs_dir.parent_path());

	const std::string hlow = ToLower(hash_prefix);
	std::sort(candidates.begin(), candidates.end(), [&](const fs::path& x, const fs::path& y) {
		auto score = [&](const fs::path& p) {
			std::string nm = ToLower(p.filename().string());
			int         sc = 0;
			if (nm.find(hlow.substr(0, std::min<size_t>(8, hlow.size()))) != std::string::npos) sc += 4;
			if (nm.find("dispatch_inputs") != std::string::npos) sc += 2;
			if (nm.find("_" + std::to_string(disp)) != std::string::npos) sc += 1;
			return sc;
		};
		return score(x) > score(y);
	});

	for (const auto& c: candidates) {
		if (ParseLogFile(c.string(), hash_prefix, disp, out)) return true;
	}
	return false;
}

static std::string ResolveFullHash(const fs::path& dump_dir, const std::string& hash_arg, uint32_t disp) {
	if (hash_arg.size() == 16) return ToLower(hash_arg);
	const std::string hlow   = ToLower(hash_arg);
	const std::string suffix = "_" + std::to_string(disp) + "_b0.bin";
	std::error_code   ec;
	for (const auto& entry: fs::directory_iterator(dump_dir, ec)) {
		if (!entry.is_regular_file(ec)) continue;
		std::string nm = ToLower(entry.path().filename().string());
		if (nm.rfind(hlow, 0) == 0 && nm.size() > suffix.size() &&
		    nm.compare(nm.size() - suffix.size(), suffix.size(), suffix) == 0) {
			return nm.substr(0, nm.size() - suffix.size());
		}
	}
	return hlow;
}

// ============================================================================
// Format Metadata & Config Schema
// ============================================================================
struct FormatInfo {
	VkFormat    fmt       = VK_FORMAT_R16G16B16A16_SFLOAT;
	uint32_t    bpp       = 8;
	uint32_t    channels  = 4;
	bool        is_float  = true;
	bool        is_half   = true;
	bool        is_uint   = false;
	bool        is_unorm  = false;
	bool        is_depth  = false;
	std::string name      = "rgba16f";
};

static FormatInfo ParseFormat(const std::string& raw) {
	const std::string f = ToLower(raw);
	if (f == "rgba32f" || f == "r32g32b32a32_sfloat") return {VK_FORMAT_R32G32B32A32_SFLOAT, 16, 4, true, false, false, false, false, "rgba32f"};
	if (f == "rgba16f" || f == "r16g16b16a16_sfloat") return {VK_FORMAT_R16G16B16A16_SFLOAT, 8, 4, true, true, false, false, false, "rgba16f"};
	if (f == "rg32f" || f == "r32g32_sfloat")         return {VK_FORMAT_R32G32_SFLOAT, 8, 2, true, false, false, false, false, "rg32f"};
	if (f == "rg16f" || f == "r16g16_sfloat")         return {VK_FORMAT_R16G16_SFLOAT, 4, 2, true, true, false, false, false, "rg16f"};
	if (f == "r32f" || f == "r32_sfloat")             return {VK_FORMAT_R32_SFLOAT, 4, 1, true, false, false, false, false, "r32f"};
	if (f == "r16f" || f == "r16_sfloat")             return {VK_FORMAT_R16_SFLOAT, 2, 1, true, true, false, false, false, "r16f"};
	if (f == "rgba32ui" || f == "r32g32b32a32_uint")  return {VK_FORMAT_R32G32B32A32_UINT, 16, 4, false, false, true, false, false, "rgba32ui"};
	if (f == "rg32ui" || f == "r32g32_uint")          return {VK_FORMAT_R32G32_UINT, 8, 2, false, false, true, false, false, "rg32ui"};
	if (f == "r32ui" || f == "r32_uint")              return {VK_FORMAT_R32_UINT, 4, 1, false, false, true, false, false, "r32ui"};
	if (f == "rgba8_unorm" || f == "rgba8")           return {VK_FORMAT_R8G8B8A8_UNORM, 4, 4, false, false, false, true, false, "rgba8_unorm"};
	if (f == "d16_unorm" || f == "d16")               return {VK_FORMAT_D16_UNORM, 2, 1, false, false, false, true, true, "d16_unorm"};
	if (f == "d32f" || f == "d32_sfloat")             return {VK_FORMAT_D32_SFLOAT, 4, 1, true, false, false, false, true, "d32f"};
	std::fprintf(stderr, "unsupported image format in config: '%s'\n", raw.c_str());
	std::exit(1);
}

struct ImageConfig {
	uint32_t    binding      = 0;
	int         index        = -1; // -1 = default for all array elements of this binding
	uint32_t    width        = 2560;
	uint32_t    height       = 1440;
	uint32_t    layers       = 1;
	uint32_t    mips         = 1;
	bool        has_array    = false;
	bool        is_array     = false;
	bool        is_3d        = false;
	std::string format       = "rgba16f";
	bool        has_output   = false;
	bool        is_output    = false;
	std::string fill         = "random"; // random, random_uint, constant, gradient, material0_mostly, zero
	float       min_val      = 0.0f;
	float       max_val      = 1.0f;
	float       mat0_prob    = 0.85f;
	float       const_val[4] = {0, 0, 0, 0};
	uint32_t    clear_u32    = 0x7fc0deadu;
	bool        has_clear    = false;
	int64_t     seed         = -1; // -1 = use shared RNG
};

struct SamplerConfig {
	uint32_t    binding    = 49;
	int         index      = -1;
	std::string filter     = "linear"; // linear, nearest
	std::string address    = "clamp";  // clamp, repeat
	bool        compare    = false;
	float       max_lod    = 16.0f;
};

struct MissingBufferConfig {
	size_t      size_bytes = 0;
	std::string fill       = "random_f32"; // random_f32, zero
	float       min_val    = -0.05f;
	float       max_val    = 0.05f;
	uint32_t    seed       = 77;
};

struct BufferCompareRule {
	uint32_t              buffer          = 0;
	std::string           mode            = "exact"; // exact, sorted_multiset, counters_only, ignore
	uint32_t              offset_dwords   = 0;
	uint32_t              count_dwords    = 0; // 0 = rest of buffer
	uint32_t              stride_dwords   = 1;
	bool                  from_push_offset = true;
	std::vector<uint32_t> counter_dwords;
};

struct ToleranceConfig {
	double   max_abs                = 0.0;
	double   max_rel                = 0.0;
	uint64_t max_ulp                = 0;
	double   max_differing_fraction = 1.0;
	bool     nan_equal_nan          = true;
	bool     allow_nondeterminism   = false;
	bool     check_dirty_bitmaps    = true;
	uint32_t max_print_diffs        = 6;
	uint64_t min_print_ulp          = 0;
};

struct BenchConfig {
	std::string                        log_path;
	bool                               has_groups             = false;
	uint32_t                           groups[3]              = {1, 1, 1};
	uint32_t                           subgroup_size          = 32;
	bool                               require_full_subgroups = true;
	uint32_t                           seed                   = 5;
	bool                               apply_push_offsets     = true;
	int                                ubo_source_buffer      = 0; // default capture buffer -> binding 56
	std::map<uint32_t, uint32_t>       binding_map;                // optional binding -> capture buffer override
	bool                               has_written_buffers    = false;
	std::vector<uint32_t>              written_buffers;
	int                                dirty_track_push_word  = -1;
	std::string                        gds_init_mode; // "" or "hair_tile_prefix"
	std::map<uint32_t, uint32_t>       gds_init_dwords;
	bool                               has_push_words         = false;
	uint32_t                           push_words[32] {};
	std::map<uint32_t, uint32_t>       push_word_overrides;
	std::map<uint32_t, MissingBufferConfig> missing_buffers;
	std::vector<ImageConfig>           images;
	std::vector<SamplerConfig>         samplers;
	std::vector<BufferCompareRule>     buffer_compare;
	ToleranceConfig                    tol;
};

static BenchConfig LoadConfig(const std::string& path) {
	BenchConfig cfg {};
	JsonVal     root = ParseJsonFile(path);
	if (!root.is_obj()) {
		std::fprintf(stderr, "config root must be a JSON object: %s\n", path.c_str());
		std::exit(1);
	}
	if (auto* v = root.get("log")) cfg.log_path = v->as_str();
	if (auto* v = root.get("groups")) {
		if (v->is_arr() && !v->a.empty()) {
			cfg.has_groups = true;
			cfg.groups[0]  = uint32_t(v->a[0].as_u64(1));
			cfg.groups[1]  = v->a.size() > 1 ? uint32_t(v->a[1].as_u64(1)) : 1u;
			cfg.groups[2]  = v->a.size() > 2 ? uint32_t(v->a[2].as_u64(1)) : 1u;
		} else if (v->is_str()) {
			cfg.has_groups = ParseGroupsTriple(v->s.c_str(), cfg.groups);
		}
	}
	if (auto* v = root.get("subgroup_size")) cfg.subgroup_size = uint32_t(v->as_u64(32));
	if (auto* v = root.get("require_full_subgroups")) cfg.require_full_subgroups = v->as_bool(true);
	if (auto* v = root.get("seed")) cfg.seed = uint32_t(v->as_u64(5));
	if (auto* v = root.get("apply_push_offsets")) cfg.apply_push_offsets = v->as_bool(true);
	if (auto* v = root.get("ubo_source_buffer")) cfg.ubo_source_buffer = int(v->as_i64(0));
	if (auto* v = root.get("dirty_track_push_word")) cfg.dirty_track_push_word = int(v->as_i64(-1));

	if (auto* v = root.get("binding_map"); v && v->is_obj()) {
		for (const auto& [k, val]: v->o) {
			cfg.binding_map[uint32_t(ParseUintAuto(k))] = uint32_t(val.as_u64(0));
		}
	}
	if (auto* v = root.get("written_buffers"); v && v->is_arr()) {
		cfg.has_written_buffers = true;
		for (const auto& item: v->a) cfg.written_buffers.push_back(uint32_t(item.as_u64(0)));
	}
	if (auto* v = root.get("gds_init")) {
		if (v->is_obj()) {
			if (auto* m = v->get("mode")) cfg.gds_init_mode = m->as_str();
			if (auto* d = v->get("dwords"); d && d->is_obj()) {
				for (const auto& [k, val]: d->o) cfg.gds_init_dwords[uint32_t(ParseUintAuto(k))] = uint32_t(val.as_u64(0));
			}
		}
	}
	if (auto* v = root.get("push_words"); v && v->is_arr()) {
		cfg.has_push_words = true;
		for (size_t i = 0; i < std::min<size_t>(32, v->a.size()); i++) cfg.push_words[i] = uint32_t(v->a[i].as_u64(0));
	}
	if (auto* v = root.get("push_word_overrides"); v && v->is_obj()) {
		for (const auto& [k, val]: v->o) cfg.push_word_overrides[uint32_t(ParseUintAuto(k))] = uint32_t(val.as_u64(0));
	}
	if (auto* v = root.get("missing_buffers"); v && v->is_obj()) {
		for (const auto& [k, val]: v->o) {
			if (!val.is_obj()) continue;
			MissingBufferConfig mb {};
			if (auto* x = val.get("size_bytes")) mb.size_bytes = size_t(x->as_u64(0));
			if (auto* x = val.get("fill")) mb.fill = x->as_str("random_f32");
			if (auto* x = val.get("min")) mb.min_val = float(x->as_double(-0.05));
			if (auto* x = val.get("max")) mb.max_val = float(x->as_double(0.05));
			if (auto* x = val.get("seed")) mb.seed = uint32_t(x->as_u64(77));
			cfg.missing_buffers[uint32_t(ParseUintAuto(k))] = mb;
		}
	}
	if (auto* v = root.get("images"); v && v->is_arr()) {
		for (const auto& item: v->a) {
			if (!item.is_obj()) continue;
			ImageConfig ic {};
			if (auto* x = item.get("binding")) ic.binding = uint32_t(x->as_u64(0));
			if (auto* x = item.get("index")) ic.index = int(x->as_i64(-1));
			if (auto* x = item.get("width")) ic.width = uint32_t(x->as_u64(2560));
			if (auto* x = item.get("height")) ic.height = uint32_t(x->as_u64(1440));
			if (auto* x = item.get("layers")) ic.layers = uint32_t(x->as_u64(1));
			if (auto* x = item.get("mips")) ic.mips = uint32_t(x->as_u64(1));
			if (auto* x = item.get("array")) {
				ic.has_array = true;
				ic.is_array  = x->as_bool(false);
			}
			if (auto* x = item.get("format")) ic.format = x->as_str("rgba16f");
			if (auto* x = item.get("output")) {
				ic.has_output = true;
				ic.is_output  = x->as_bool(false);
			}
			if (auto* x = item.get("fill")) ic.fill = x->as_str("random");
			if (auto* x = item.get("min")) ic.min_val = float(x->as_double(0.0));
			if (auto* x = item.get("max")) ic.max_val = float(x->as_double(1.0));
			if (auto* x = item.get("mat0_prob")) ic.mat0_prob = float(x->as_double(0.85));
			if (auto* x = item.get("clear_u32")) {
				ic.has_clear = true;
				ic.clear_u32 = uint32_t(x->as_u64(0));
			}
			if (auto* x = item.get("seed")) ic.seed = x->as_i64(-1);
			if (auto* x = item.get("value")) {
				if (x->is_arr()) {
					for (size_t c = 0; c < std::min<size_t>(4, x->a.size()); c++) ic.const_val[c] = float(x->a[c].as_double(0.0));
				} else if (x->is_num()) {
					for (int c = 0; c < 4; c++) ic.const_val[c] = float(x->as_double(0.0));
				}
			}
			cfg.images.push_back(ic);
		}
	}
	if (auto* v = root.get("samplers"); v && v->is_arr()) {
		for (const auto& item: v->a) {
			if (!item.is_obj()) continue;
			SamplerConfig sc {};
			if (auto* x = item.get("binding")) sc.binding = uint32_t(x->as_u64(49));
			if (auto* x = item.get("index")) sc.index = int(x->as_i64(-1));
			if (auto* x = item.get("filter")) sc.filter = x->as_str("linear");
			if (auto* x = item.get("address")) sc.address = x->as_str("clamp");
			if (auto* x = item.get("compare")) sc.compare = x->as_bool(false);
			if (auto* x = item.get("max_lod")) sc.max_lod = float(x->as_double(16.0));
			cfg.samplers.push_back(sc);
		}
	}
	if (auto* v = root.get("buffer_compare"); v && v->is_arr()) {
		for (const auto& item: v->a) {
			if (!item.is_obj()) continue;
			BufferCompareRule r {};
			if (auto* x = item.get("buffer")) r.buffer = uint32_t(x->as_u64(0));
			if (auto* x = item.get("mode")) r.mode = x->as_str("exact");
			if (auto* x = item.get("offset_dwords")) r.offset_dwords = uint32_t(x->as_u64(0));
			if (auto* x = item.get("count_dwords")) r.count_dwords = uint32_t(x->as_u64(0));
			if (auto* x = item.get("stride_dwords")) r.stride_dwords = std::max<uint32_t>(1, uint32_t(x->as_u64(1)));
			if (auto* x = item.get("from_push_offset")) r.from_push_offset = x->as_bool(true);
			if (auto* x = item.get("counter_dwords"); x && x->is_arr()) {
				for (const auto& c: x->a) r.counter_dwords.push_back(uint32_t(c.as_u64(0)));
			}
			cfg.buffer_compare.push_back(r);
		}
	}
	if (auto* v = root.get("tolerances"); v && v->is_obj()) {
		if (auto* x = v->get("max_abs")) cfg.tol.max_abs = x->as_double(0.0);
		if (auto* x = v->get("max_rel")) cfg.tol.max_rel = x->as_double(0.0);
		if (auto* x = v->get("max_ulp")) cfg.tol.max_ulp = x->as_u64(0);
		if (auto* x = v->get("max_differing_fraction")) cfg.tol.max_differing_fraction = x->as_double(1.0);
		if (auto* x = v->get("nan_equal_nan")) cfg.tol.nan_equal_nan = x->as_bool(true);
		if (auto* x = v->get("allow_nondeterminism")) cfg.tol.allow_nondeterminism = x->as_bool(false);
		if (auto* x = v->get("check_dirty_bitmaps")) cfg.tol.check_dirty_bitmaps = x->as_bool(true);
		if (auto* x = v->get("max_print_diffs")) cfg.tol.max_print_diffs = uint32_t(x->as_u64(6));
		if (auto* x = v->get("min_print_ulp")) cfg.tol.min_print_ulp = x->as_u64(0);
	}
	return cfg;
}

// ============================================================================
// Image Creation & Synthetic Fill
// ============================================================================
struct Img {
	VkImage     img       = VK_NULL_HANDLE;
	VkImageView view      = VK_NULL_HANDLE;
	FormatInfo  fi {};
	uint32_t    binding   = 0;
	uint32_t    index     = 0;
	uint32_t    w = 0, h = 0, layers = 1, mips = 1;
	bool        is_array  = false;
	bool        is_3d     = false;
	bool        is_output = false;
	uint32_t    clear_u32 = 0;
	Buf         readback {};
};

static Img MakeImg(const FormatInfo& fi, uint32_t w, uint32_t h, uint32_t layers, uint32_t mips,
                   VkImageUsageFlags usage, bool is_array, bool is_3d = false) {
	Img               r {};
	r.fi       = fi;
	r.w        = w;
	r.h        = h;
	r.layers   = layers;
	r.mips     = mips;
	r.is_array = is_3d ? false : is_array;
	r.is_3d    = is_3d;

	const uint32_t           arr_layers = is_3d ? 1u : layers;
	VkImageCreateInfo        ci {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	ci.imageType   = is_3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
	ci.format      = fi.fmt;
	ci.extent      = {w, h, is_3d ? layers : 1u};
	ci.mipLevels   = mips;
	ci.arrayLayers = arr_layers;
	ci.samples     = VK_SAMPLE_COUNT_1_BIT;
	ci.tiling      = VK_IMAGE_TILING_OPTIMAL;
	ci.usage       = usage | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	CHECK(vkCreateImage(dev, &ci, nullptr, &r.img));

	VkMemoryRequirements mr {};
	vkGetImageMemoryRequirements(dev, r.img, &mr);
	VkMemoryAllocateInfo ai {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.allocationSize  = mr.size;
	ai.memoryTypeIndex = MemType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	VkDeviceMemory mem = VK_NULL_HANDLE;
	CHECK(vkAllocateMemory(dev, &ai, nullptr, &mem));
	CHECK(vkBindImageMemory(dev, r.img, mem, 0));

	const VkImageAspectFlags aspect = fi.is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
	VkImageViewCreateInfo    vi {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	vi.image            = r.img;
	vi.viewType         = is_3d ? VK_IMAGE_VIEW_TYPE_3D : (is_array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D);
	vi.format           = fi.fmt;
	vi.subresourceRange = {aspect, 0, mips, 0, arr_layers};
	CHECK(vkCreateImageView(dev, &vi, nullptr, &r.view));

	// Transition to VK_IMAGE_LAYOUT_GENERAL
	Begin();
	VkImageMemoryBarrier b {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	b.dstAccessMask    = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	b.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
	b.newLayout        = VK_IMAGE_LAYOUT_GENERAL;
	b.image            = r.img;
	b.subresourceRange = {aspect, 0, mips, 0, arr_layers};
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
	                     nullptr, 1, &b);
	Submit();
	return r;
}

static void FillImage(const Img& im, const ImageConfig& ic, std::mt19937& shared_rng) {
	std::mt19937 local_rng;
	std::mt19937& rng = (ic.seed >= 0) ? (local_rng.seed(uint32_t(ic.seed)), local_rng) : shared_rng;
	auto uni = [&](float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(rng); };

	size_t total_texels = 0;
	for (uint32_t m = 0; m < im.mips; m++) {
		total_texels += size_t(std::max(im.w >> m, 1u)) * std::max(im.h >> m, 1u) * im.layers;
	}
	const size_t total_bytes = total_texels * im.fi.bpp;
	Buf          st          = MakeBuf(total_bytes, true);
	auto*        bytes_out   = static_cast<uint8_t*>(st.map);
	const std::string mode   = ToLower(ic.fill);

	if (mode == "zero") {
		std::memset(bytes_out, 0, total_bytes);
	} else if (im.fi.is_uint && mode == "random_uint") {
		auto* p = static_cast<uint32_t*>(st.map);
		for (size_t i = 0; i < total_texels * im.fi.channels; i++) p[i] = uint32_t(rng());
	} else {
		// Per-texel generator supporting all mip levels & layers
		size_t texel_idx = 0;
		for (uint32_t m = 0; m < im.mips; m++) {
			const uint32_t mw = std::max(im.w >> m, 1u);
			const uint32_t mh = std::max(im.h >> m, 1u);
			for (uint32_t l = 0; l < im.layers; l++) {
				for (uint32_t y = 0; y < mh; y++) {
					for (uint32_t x = 0; x < mw; x++) {
						float vals[4] = {0, 0, 0, 0};
						for (uint32_t c = 0; c < im.fi.channels; c++) {
							if (mode == "constant") {
								vals[c] = ic.const_val[c];
							} else if (mode == "gradient") {
								const float fx = mw > 1 ? float(x) / float(mw - 1) : 0.0f;
								const float fy = mh > 1 ? float(y) / float(mh - 1) : 0.0f;
								const float t  = (c == 0) ? fx : (c == 1) ? fy : (c == 2) ? 0.5f * (fx + fy) : 1.0f;
								vals[c]        = ic.min_val + t * (ic.max_val - ic.min_val);
							} else if (mode == "material0_mostly") {
								if (c < 3) {
									vals[c] = uni(ic.min_val, ic.max_val);
								} else {
									const uint32_t mat = uni(0.0f, 1.0f) < ic.mat0_prob ? 0u : uint32_t(uni(0.0f, 15.99f));
									vals[c]            = float((uint32_t(uni(0.0f, 15.99f)) << 4) | mat) / 255.0f;
								}
							} else { // "random"
								vals[c] = uni(ic.min_val, ic.max_val);
							}
						}

						uint8_t* dst = bytes_out + texel_idx * im.fi.bpp;
						if (im.fi.is_half) {
							auto* p = reinterpret_cast<uint16_t*>(dst);
							for (uint32_t c = 0; c < im.fi.channels; c++) p[c] = ToHalf(vals[c]);
						} else if (im.fi.is_float) {
							auto* p = reinterpret_cast<float*>(dst);
							for (uint32_t c = 0; c < im.fi.channels; c++) p[c] = vals[c];
						} else if (im.fi.is_uint) {
							auto* p = reinterpret_cast<uint32_t*>(dst);
							for (uint32_t c = 0; c < im.fi.channels; c++) p[c] = uint32_t(vals[c]);
						} else if (im.fi.is_unorm && im.fi.fmt == VK_FORMAT_D16_UNORM) {
							auto* p = reinterpret_cast<uint16_t*>(dst);
							p[0]    = uint16_t(std::clamp(vals[0], 0.0f, 1.0f) * 65535.0f);
						} else if (im.fi.is_unorm) {
							for (uint32_t c = 0; c < im.fi.channels; c++) {
								dst[c] = uint8_t(std::clamp(vals[c], 0.0f, 1.0f) * 255.0f);
							}
						}
						texel_idx++;
					}
				}
			}
		}
	}

	const VkImageAspectFlags       aspect = im.fi.is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
	std::vector<VkBufferImageCopy> cps;
	size_t                         at = 0;
	for (uint32_t m = 0; m < im.mips; m++) {
		VkBufferImageCopy c {};
		c.bufferOffset     = at * im.fi.bpp;
		c.imageSubresource = {aspect, m, 0, im.is_3d ? 1u : im.layers};
		c.imageExtent      = {std::max(im.w >> m, 1u), std::max(im.h >> m, 1u), im.is_3d ? std::max(im.layers >> m, 1u) : 1u};
		cps.push_back(c);
		at += size_t(c.imageExtent.width) * c.imageExtent.height * (im.is_3d ? c.imageExtent.depth : im.layers);
	}
	Begin();
	vkCmdCopyBufferToImage(cmd, st.buf, im.img, VK_IMAGE_LAYOUT_GENERAL, uint32_t(cps.size()), cps.data());
	Submit();
}

// ============================================================================
// Comparison Statistics & Reporting
// ============================================================================
struct FloatDiffStats {
	uint64_t total_elems = 0;
	uint64_t diff_elems  = 0;
	uint64_t tol_exceeds = 0;
	uint64_t ulp_1       = 0;
	uint64_t ulp_2_3     = 0;
	uint64_t ulp_4_plus  = 0;
	uint64_t nan_inf     = 0;
	uint64_t max_ulp     = 0;
	double   max_abs     = 0.0;
	double   max_rel     = 0.0;
};

static bool ExceedsTolerance(double fa, double fb, uint64_t ulp, const ToleranceConfig& tol) {
	if (!std::isfinite(fa) || !std::isfinite(fb)) return true;
	const double abs_err = std::fabs(fa - fb);
	const double den     = std::max(std::fabs(fa), std::fabs(fb));
	const double rel_err = den > 0.0 ? (abs_err / den) : 0.0;

	if (tol.max_ulp == 0 && tol.max_abs == 0.0 && tol.max_rel == 0.0) return true;
	const bool ok_ulp = (tol.max_ulp == 0) || (ulp <= tol.max_ulp);
	const bool ok_err = (tol.max_abs == 0.0 && tol.max_rel == 0.0) ||
	                    (tol.max_abs > 0.0 && abs_err <= tol.max_abs) ||
	                    (tol.max_rel > 0.0 && rel_err <= tol.max_rel);
	return !(ok_ulp && ok_err);
}

static void AccumulateFloatDiff(FloatDiffStats& st, double fa, double fb, uint64_t ulp, const ToleranceConfig& tol) {
	st.diff_elems++;
	if (!std::isfinite(fa) || !std::isfinite(fb)) {
		st.nan_inf++;
		st.tol_exceeds++;
		return;
	}
	if (ulp == 1) st.ulp_1++;
	else if (ulp <= 3) st.ulp_2_3++;
	else if (ulp >= 4) st.ulp_4_plus++;
	st.max_ulp = std::max(st.max_ulp, ulp);

	const double abs_err = std::fabs(fa - fb);
	const double den     = std::max(std::fabs(fa), std::fabs(fb));
	const double rel_err = den > 0.0 ? (abs_err / den) : 0.0;
	st.max_abs           = std::max(st.max_abs, abs_err);
	st.max_rel           = std::max(st.max_rel, rel_err);
	if (ExceedsTolerance(fa, fb, ulp, tol)) st.tol_exceeds++;
}

static std::vector<uint32_t> ReadDumpFile(const fs::path& path) {
	std::ifstream f(path, std::ios::binary);
	if (!f) return {};
	std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	std::vector<uint32_t> w((b.size() + 3) / 4, 0);
	if (!b.empty()) std::memcpy(w.data(), b.data(), b.size());
	return w;
}

// ============================================================================
// Main
// ============================================================================
static void PrintUsage() {
	std::fprintf(stderr,
	             "Usage: dispatchbench <a.spv> <b.spv> <dump dir> <hash> <n>\n"
	             "                     [--config x.json] [--log path] [--runs 11] [--groups XxYxZ] [--seed 5]\n");
}

int main(int argc, char** argv) {
	if (argc < 6) {
		PrintUsage();
		return 1;
	}
	const std::string spv_a_path = argv[1];
	const std::string spv_b_path = argv[2];
	const fs::path    dump_dir   = argv[3];
	const std::string hash_arg   = argv[4];
	const uint32_t    disp_n     = uint32_t(std::strtoul(argv[5], nullptr, 10));

	std::string config_path;
	std::string cli_log_path;
	int         runs         = 11;
	bool        cli_has_grp  = false;
	uint32_t    cli_grp[3]   = {1, 1, 1};
	bool        cli_has_seed = false;
	uint32_t    cli_seed     = 5;

	for (int i = 6; i < argc; i++) {
		std::string arg = argv[i];
		if (arg == "--config" && i + 1 < argc) config_path = argv[++i];
		else if (arg == "--log" && i + 1 < argc) cli_log_path = argv[++i];
		else if (arg == "--runs" && i + 1 < argc) runs = std::max(1, std::atoi(argv[++i]));
		else if (arg == "--groups" && i + 1 < argc) {
			if (!ParseGroupsTriple(argv[++i], cli_grp)) {
				std::fprintf(stderr, "invalid --groups value (expected XxYxZ)\n");
				return 1;
			}
			cli_has_grp = true;
		} else if (arg == "--seed" && i + 1 < argc) {
			cli_seed     = uint32_t(std::strtoul(argv[++i], nullptr, 10));
			cli_has_seed = true;
		} else {
			std::fprintf(stderr, "unknown or incomplete option: %s\n", arg.c_str());
			PrintUsage();
			return 1;
		}
	}

	// 1. Parse both SPIR-V modules & print interface check FIRST
	auto          code_a = ReadSpv(spv_a_path);
	auto          code_b = ReadSpv(spv_b_path);
	SpvModuleInfo spv_a  = ParseSpirv(code_a, "A");
	SpvModuleInfo spv_b  = ParseSpirv(code_b, "B");
	auto          merged = CheckAndMergeInterfaces(spv_a, spv_b);

	// Reject BDA-only page-table shaders cleanly (handled by bdabench)
	bool has_bda_pagetable = false;
	for (const auto& b: merged) {
		if (b.set == 0 && (b.binding == 51 || b.binding == 52 || b.binding == 54)) has_bda_pagetable = true;
	}
	if (has_bda_pagetable) {
		std::fprintf(stderr, "ERROR: shader uses BDA page-table bindings (51/52/54); use bdabench instead.\n");
		return 1;
	}

	// 2. Load config (if given)
	BenchConfig cfg {};
	if (!config_path.empty()) cfg = LoadConfig(config_path);
	if (cli_has_seed) cfg.seed = cli_seed;

	// 3. Locate and parse capture log (dispatch-inputs + push-words)
	CaptureLog cap {};
	bool       got_log = false;
	if (!cli_log_path.empty()) {
		got_log = ParseLogFile(cli_log_path, hash_arg, disp_n, cap);
		if (!got_log) {
			std::fprintf(stderr, "ERROR: could not find dispatch #%u for %s in %s\n", disp_n, hash_arg.c_str(), cli_log_path.c_str());
			return 1;
		}
	} else if (!cfg.log_path.empty()) {
		fs::path lp = cfg.log_path;
		if (!fs::exists(lp) && !config_path.empty()) lp = fs::path(config_path).parent_path() / cfg.log_path;
		if (!fs::exists(lp)) lp = dump_dir / cfg.log_path;
		got_log = ParseLogFile(lp.string(), hash_arg, disp_n, cap);
	} else {
		got_log = DiscoverCaptureLog(dump_dir, hash_arg, disp_n, cap);
	}

	const std::string full_hash = !cap.full_hash.empty() ? cap.full_hash : ResolveFullHash(dump_dir, hash_arg, disp_n);

	// Resolve push constants (log -> config push_words -> config push_word_overrides)
	uint32_t pc[32] {};
	if (cap.found_push) std::memcpy(pc, cap.push_words, sizeof(pc));
	if (cfg.has_push_words) std::memcpy(pc, cfg.push_words, sizeof(pc));
	for (const auto& [idx, val]: cfg.push_word_overrides) {
		if (idx < 32) pc[idx] = val;
	}
	if (!cap.found_push && !cfg.has_push_words && cfg.push_word_overrides.empty()) {
		std::printf("[WARN] no push-words found in log or config; using all-zero push constants.\n");
	}

	// Resolve dispatch group counts (CLI > config > log > fallback 1x1x1)
	uint32_t groups[3] = {1, 1, 1};
	if (cli_has_grp) {
		std::memcpy(groups, cli_grp, sizeof(groups));
	} else if (cfg.has_groups) {
		std::memcpy(groups, cfg.groups, sizeof(groups));
	} else if (cap.found_dispatch && cap.groups[0] > 0) {
		std::memcpy(groups, cap.groups, sizeof(groups));
	} else {
		std::fprintf(stderr, "ERROR: no dispatch group count found in log, config, or --groups.\n");
		return 1;
	}

	// Determine buffer count NB from binding 0 in merged SPIR-V (or log)
	uint32_t nb = 0;
	bool     b0_non_writable = true;
	for (const auto& b: merged) {
		if (b.set == 0 && b.binding == 0 && b.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
			nb              = b.count;
			b0_non_writable = b.non_writable;
		}
	}
	if (nb == 0 && cap.num_buffers > 0) nb = cap.num_buffers;

	// 4. Load capture buffers (applying push-word byte offsets)
	std::vector<std::vector<uint32_t>> buf_data(nb);
	std::vector<uint32_t>              buf_off(nb, 0);
	for (uint32_t i = 0; i < nb; i++) {
		buf_off[i] = cfg.apply_push_offsets ? ((pc[i / 4] >> (8 * (i % 4))) & 255u) : 0u;
		char fname[128];
		std::snprintf(fname, sizeof(fname), "%s_%u_b%u.bin", full_hash.c_str(), disp_n, i);
		fs::path fpath = dump_dir / fname;
		auto     raw   = ReadDumpFile(fpath);
		if (raw.empty()) {
			auto mit = cfg.missing_buffers.find(i);
			if (mit != cfg.missing_buffers.end() && mit->second.size_bytes > 0) {
				const auto& mb = mit->second;
				raw.assign((mb.size_bytes + 3) / 4, 0);
				if (ToLower(mb.fill) == "random_f32") {
					std::mt19937                          brng(mb.seed);
					std::uniform_real_distribution<float> dist(mb.min_val, mb.max_val);
					for (auto& w: raw) w = U32(dist(brng));
				}
				std::printf("buffer %u: synthesized (%zu bytes, %s)\n", i, mb.size_bytes, mb.fill.c_str());
			} else {
				std::fprintf(stderr, "ERROR: missing dump file %s\n", fpath.string().c_str());
				return 1;
			}
		}
		buf_data[i].assign((buf_off[i] + raw.size() * 4 + 3) / 4, 0);
		std::memcpy(reinterpret_cast<uint8_t*>(buf_data[i].data()) + buf_off[i], raw.data(), raw.size() * 4);
	}

	// Determine written buffers (config > log written=1 > SPIR-V writable)
	std::vector<uint32_t> written_bufs;
	if (cfg.has_written_buffers) {
		written_bufs = cfg.written_buffers;
	} else if (cap.found_dispatch && !cap.buffers.empty()) {
		for (const auto& [idx, meta]: cap.buffers) {
			if (meta.written && idx < nb) written_bufs.push_back(idx);
		}
	} else if (!b0_non_writable) {
		for (uint32_t i = 0; i < nb; i++) written_bufs.push_back(i);
	}
	std::sort(written_bufs.begin(), written_bufs.end());
	written_bufs.erase(std::unique(written_bufs.begin(), written_bufs.end()), written_bufs.end());

	std::printf("\n=== Dispatch Setup ===\n");
	std::printf("hash=%s dispatch=#%u groups=%ux%ux%u buffers=%u written=%zu seed=%u runs=%d\n",
	            full_hash.c_str(), disp_n, groups[0], groups[1], groups[2], nb, written_bufs.size(), cfg.seed, runs);
	if (got_log) std::printf("log=%s\n", cap.log_path.c_str());

	// 5. Initialize Vulkan 1.3
	HMODULE lib = LoadLibraryA("vulkan-1.dll");
	if (!lib) {
		std::fprintf(stderr, "ERROR: cannot load vulkan-1.dll\n");
		return 1;
	}
	gipa              = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");
	pvkCreateInstance = (PFN_vkCreateInstance)gipa(nullptr, "vkCreateInstance");
	VkApplicationInfo app {VK_STRUCTURE_TYPE_APPLICATION_INFO};
	app.apiVersion = VK_API_VERSION_1_3;
	VkInstanceCreateInfo ici {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
	ici.pApplicationInfo = &app;
	VkInstance inst      = VK_NULL_HANDLE;
	CHECK(pvkCreateInstance(&ici, nullptr, &inst));
#undef FN
#define FN(x) x = (PFN_##x)gipa(inst, #x);
	VKFNS

	uint32_t pd_count = 0;
	vkEnumeratePhysicalDevices(inst, &pd_count, nullptr);
	if (pd_count == 0) {
		std::fprintf(stderr, "ERROR: no Vulkan physical devices found\n");
		return 1;
	}
	std::vector<VkPhysicalDevice> pds(pd_count);
	vkEnumeratePhysicalDevices(inst, &pd_count, pds.data());
	phys = pds[0];
	for (auto p: pds) {
		VkPhysicalDeviceProperties pr {};
		vkGetPhysicalDeviceProperties(p, &pr);
		if (pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) phys = p;
	}
	VkPhysicalDeviceProperties props {};
	vkGetPhysicalDeviceProperties(phys, &props);
	vkGetPhysicalDeviceMemoryProperties(phys, &memprops);
	std::printf("device=%s\n", props.deviceName);

	// Select a compute-capable queue family
	uint32_t qf_count = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(phys, &qf_count, nullptr);
	std::vector<VkQueueFamilyProperties> qfs(qf_count);
	vkGetPhysicalDeviceQueueFamilyProperties(phys, &qf_count, qfs.data());
	uint32_t qfam = 0;
	for (uint32_t i = 0; i < qf_count; i++) {
		if (qfs[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
			qfam = i;
			break;
		}
	}

	// Check supported device extensions
	uint32_t ext_count = 0;
	vkEnumerateDeviceExtensionProperties(phys, nullptr, &ext_count, nullptr);
	std::vector<VkExtensionProperties> avail_exts(ext_count);
	vkEnumerateDeviceExtensionProperties(phys, nullptr, &ext_count, avail_exts.data());
	auto hasExt = [&](const char* name) {
		for (const auto& e: avail_exts)
			if (std::strcmp(e.extensionName, name) == 0) return true;
		return false;
	};
	const bool have_rob2 = hasExt(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
	const bool have_exe  = hasExt(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);

	// Query supported features and enable the intersection
	VkPhysicalDeviceRobustness2FeaturesEXT                  avail_rob {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
	VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR avail_exe {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
	VkPhysicalDeviceVulkan13Features                        avail_13 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
	VkPhysicalDeviceVulkan12Features                        avail_12 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
	VkPhysicalDeviceVulkan11Features                        avail_11 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
	VkPhysicalDeviceFeatures2                               avail_f2 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
	void**                                                  tail = &avail_f2.pNext;
	*tail = &avail_11; tail = &avail_11.pNext;
	*tail = &avail_12; tail = &avail_12.pNext;
	*tail = &avail_13; tail = &avail_13.pNext;
	if (have_exe)  { *tail = &avail_exe; tail = &avail_exe.pNext; }
	if (have_rob2) { *tail = &avail_rob; tail = &avail_rob.pNext; }
	vkGetPhysicalDeviceFeatures2(phys, &avail_f2);

	VkPhysicalDeviceRobustness2FeaturesEXT                  en_rob {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
	VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR en_exe {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
	VkPhysicalDeviceVulkan13Features                        en_13 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
	VkPhysicalDeviceVulkan12Features                        en_12 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
	VkPhysicalDeviceVulkan11Features                        en_11 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
	VkPhysicalDeviceFeatures2                               en_f2 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};

	en_f2.features.robustBufferAccess                   = avail_f2.features.robustBufferAccess;
	en_f2.features.shaderInt64                          = avail_f2.features.shaderInt64;
	en_f2.features.shaderInt16                          = avail_f2.features.shaderInt16;
	en_f2.features.shaderStorageImageWriteWithoutFormat = avail_f2.features.shaderStorageImageWriteWithoutFormat;
	en_f2.features.shaderStorageImageReadWithoutFormat  = avail_f2.features.shaderStorageImageReadWithoutFormat;
	en_f2.features.shaderImageGatherExtended            = avail_f2.features.shaderImageGatherExtended;

	en_11.storageBuffer16BitAccess                      = avail_11.storageBuffer16BitAccess;
	en_11.uniformAndStorageBuffer16BitAccess            = avail_11.uniformAndStorageBuffer16BitAccess;

	en_12.bufferDeviceAddress                           = avail_12.bufferDeviceAddress;
	en_12.scalarBlockLayout                             = avail_12.scalarBlockLayout;
	en_12.shaderFloat16                                 = avail_12.shaderFloat16;
	en_12.shaderInt8                                    = avail_12.shaderInt8;
	en_12.storageBuffer8BitAccess                       = avail_12.storageBuffer8BitAccess;
	en_12.uniformAndStorageBuffer8BitAccess             = avail_12.uniformAndStorageBuffer8BitAccess;
	en_12.runtimeDescriptorArray                        = avail_12.runtimeDescriptorArray;
	en_12.shaderSampledImageArrayNonUniformIndexing     = avail_12.shaderSampledImageArrayNonUniformIndexing;
	en_12.shaderStorageBufferArrayNonUniformIndexing    = avail_12.shaderStorageBufferArrayNonUniformIndexing;
	en_12.shaderStorageImageArrayNonUniformIndexing     = avail_12.shaderStorageImageArrayNonUniformIndexing;

	en_13.subgroupSizeControl                           = avail_13.subgroupSizeControl;
	en_13.computeFullSubgroups                          = avail_13.computeFullSubgroups;
	en_13.maintenance4                                  = avail_13.maintenance4;

	en_exe.pipelineExecutableInfo                       = avail_exe.pipelineExecutableInfo;
	en_rob.robustBufferAccess2                          = avail_rob.robustBufferAccess2;
	en_rob.robustImageAccess2                           = avail_rob.robustImageAccess2;
	en_rob.nullDescriptor                               = avail_rob.nullDescriptor;

	std::vector<const char*> enabled_exts;
	void**                   etail = &en_f2.pNext;
	*etail = &en_11; etail = &en_11.pNext;
	*etail = &en_12; etail = &en_12.pNext;
	*etail = &en_13; etail = &en_13.pNext;
	if (have_exe)  { enabled_exts.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME); *etail = &en_exe; etail = &en_exe.pNext; }
	if (have_rob2) { enabled_exts.push_back(VK_EXT_ROBUSTNESS_2_EXTENSION_NAME); *etail = &en_rob; etail = &en_rob.pNext; }

	float                   prio = 1.0f;
	VkDeviceQueueCreateInfo qci {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
	qci.queueFamilyIndex = qfam;
	qci.queueCount       = 1;
	qci.pQueuePriorities = &prio;

	VkDeviceCreateInfo dci {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
	dci.pNext                   = &en_f2;
	dci.queueCreateInfoCount    = 1;
	dci.pQueueCreateInfos       = &qci;
	dci.enabledExtensionCount   = uint32_t(enabled_exts.size());
	dci.ppEnabledExtensionNames = enabled_exts.data();
	CHECK(vkCreateDevice(phys, &dci, nullptr, &dev));
	vkGetDeviceQueue(dev, qfam, 0, &queue);

	VkCommandPoolCreateInfo cpi {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
	cpi.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	cpi.queueFamilyIndex = qfam;
	VkCommandPool pool   = VK_NULL_HANDLE;
	CHECK(vkCreateCommandPool(dev, &cpi, nullptr, &pool));
	VkCommandBufferAllocateInfo cai {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
	cai.commandPool        = pool;
	cai.commandBufferCount = 1;
	CHECK(vkAllocateCommandBuffers(dev, &cai, &cmd));

	// 6. Allocate & upload buffers
	std::vector<Buf> dbuf(nb), hbuf(nb), rbuf(nb);
	for (uint32_t i = 0; i < nb; i++) {
		const size_t bytes = std::max<size_t>(buf_data[i].size() * 4, 16);
		dbuf[i]            = MakeBuf(bytes, false);
		hbuf[i]            = MakeBuf(bytes, true);
		std::memset(hbuf[i].map, 0, bytes);
		std::memcpy(hbuf[i].map, buf_data[i].data(), buf_data[i].size() * 4);
		Begin();
		VkBufferCopy c {0, 0, bytes};
		vkCmdCopyBuffer(cmd, hbuf[i].buf, dbuf[i].buf, 1, &c);
		Submit();
	}
	for (uint32_t i: written_bufs) rbuf[i] = MakeBuf(dbuf[i].size, true);

	// UBO (binding 56) & GDS (binding 50)
	bool has_ubo = false, has_gds = false;
	for (const auto& b: merged) {
		if (b.set == 0 && b.binding == 56) has_ubo = true;
		if (b.set == 0 && b.binding == 50) has_gds = true;
	}
	Buf ubo {};
	if (has_ubo) {
		uint32_t src_idx = cfg.binding_map.count(56) ? cfg.binding_map[56] : uint32_t(std::max(0, cfg.ubo_source_buffer));
		if (src_idx >= nb) {
			std::fprintf(stderr, "ERROR: UBO binding 56 source buffer %u out of range (NB=%u)\n", src_idx, nb);
			return 1;
		}
		ubo = MakeBuf(65536, true);
		std::memset(ubo.map, 0, 65536);
		std::memcpy(ubo.map, buf_data[src_idx].data(), std::min<size_t>(buf_data[src_idx].size() * 4, 65536));
		std::printf("binding 56 (UBO) <- capture buffer %u (dword[0]=0x%08x)\n",
		            src_idx, buf_data[src_idx][buf_off[src_idx] / 4]);
	}

	Buf gds {}, gdsh {}, gdsr {};
	if (has_gds) {
		gds  = MakeBuf(65536, false);
		gdsh = MakeBuf(65536, true);
		gdsr = MakeBuf(64, true);
		std::memset(gdsh.map, 0, 65536);
		auto* gptr = static_cast<uint32_t*>(gdsh.map);
		if (cfg.gds_init_mode == "hair_tile_prefix" && nb >= 3) {
			const uint32_t* cb = buf_data[0].data() + buf_off[0] / 4;
			const uint32_t  gw = cb[24], gh = cb[25];
			const uint32_t* t2    = buf_data[2].data() + buf_off[2] / 4;
			const size_t    tlen  = buf_data[2].size() - buf_off[2] / 4;
			uint32_t        tiles = 0;
			std::vector<uint8_t> seen(size_t(gw) * gh, 0);
			while (2 * tiles + 1 < tlen) {
				const uint32_t p = t2[2 * tiles], m = t2[2 * tiles + 1];
				const uint32_t x = p & 0x3fffu, y = (p >> 14) & 0x1fffu;
				if (m == 0 || x >= gw || y >= gh || seen[size_t(y) * gw + x]) break;
				seen[size_t(y) * gw + x] = 1;
				tiles++;
			}
			gptr[0] = tiles;
			std::printf("binding 50 (GDS): hair_tile_prefix grid %ux%u -> %u tiles\n", gw, gh, tiles);
		}
		for (const auto& [dw, val]: cfg.gds_init_dwords) {
			if (dw < 16384) gptr[dw] = val;
		}
	}

	// Optional BDA dirty-tracking table + per-written-buffer bitmaps
	Buf              dirty_table {};
	std::vector<Buf> dirty_bitmap(nb);
	const bool       use_dirty_track = (cfg.dirty_track_push_word >= 0 && cfg.dirty_track_push_word + 1 < 32 && nb > 0);
	if (use_dirty_track) {
		dirty_table = MakeBuf(16 * nb, true, true);
		std::memset(dirty_table.map, 0, dirty_table.size);
		for (uint32_t i: written_bufs) {
			const uint32_t z = 256u * i;
			const uint32_t w = z + uint32_t(buf_data[i].size() * 4);
			dirty_bitmap[i]  = MakeBuf(((w >> 7) + 1) * 4, true, true);
			auto* e          = static_cast<uint32_t*>(dirty_table.map) + 4 * i;
			e[0] = uint32_t(dirty_bitmap[i].addr);
			e[1] = uint32_t(dirty_bitmap[i].addr >> 32);
			e[2] = z;
			e[3] = w;
		}
		pc[cfg.dirty_track_push_word]     = uint32_t(dirty_table.addr);
		pc[cfg.dirty_track_push_word + 1] = uint32_t(dirty_table.addr >> 32);
		std::printf("dirty-track BDA table at push words %d..%d (addr=0x%llx)\n",
		            cfg.dirty_track_push_word, cfg.dirty_track_push_word + 1, (unsigned long long)dirty_table.addr);
	}

	// 7. Create & synthesize images and samplers from SPIR-V + config
	std::mt19937                      shared_rng(cfg.seed);
	std::map<uint32_t, std::vector<Img>> binding_imgs;
	std::vector<std::pair<uint32_t, uint32_t>> output_imgs; // (binding, index)
	std::map<uint32_t, std::vector<VkSampler>> binding_samps;

	auto findImageCfg = [&](const SpvBinding& sb, uint32_t elem_idx) -> ImageConfig {
		ImageConfig out {};
		out.binding   = sb.binding;
		out.index     = int(elem_idx);
		out.is_output = (sb.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
		out.is_array  = sb.img_arrayed;
		out.is_3d     = (sb.img_dim == 2u);
		if (sb.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) {
			out.format    = (sb.img_sampled_type == 'u') ? "r32ui" : "rgba32f";
			out.clear_u32 = (sb.img_sampled_type == 'u') ? 0x00007777u : 0x7fc0deadu;
		} else {
			out.format = (sb.img_sampled_type == 'u') ? "rgba32ui" : "rgba16f";
			out.fill   = (sb.img_sampled_type == 'u') ? "random_uint" : "random";
		}

		bool matched = false;
		// Apply binding-wide default first (index == -1), then element-specific override (index == elem_idx)
		for (int pass = 0; pass < 2; pass++) {
			for (const auto& ic: cfg.images) {
				if (ic.binding != sb.binding) continue;
				if ((pass == 0 && ic.index == -1) || (pass == 1 && ic.index == int(elem_idx))) {
					matched      = true;
					out.width    = ic.width;
					out.height   = ic.height;
					out.layers   = ic.layers;
					out.mips     = ic.mips;
					if (ic.has_array) out.is_array = ic.is_array;
					else if (ic.layers > 1) out.is_array = true;
					out.format    = ic.format;
					if (ic.has_output) out.is_output = ic.is_output;
					out.fill      = ic.fill;
					out.min_val   = ic.min_val;
					out.max_val   = ic.max_val;
					out.mat0_prob = ic.mat0_prob;
					for (int c = 0; c < 4; c++) out.const_val[c] = ic.const_val[c];
					if (ic.has_clear) out.clear_u32 = ic.clear_u32;
					out.seed = ic.seed;
				}
			}
		}
		if (!matched) {
			std::printf("[WARN] image binding %u[%u] not in config; synthesizing default %ux%u %s\n",
			            sb.binding, elem_idx, out.width, out.height, out.format.c_str());
		}
		return out;
	};

	for (const auto& sb: merged) {
		if (sb.set != 0) continue;
		if (sb.type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || sb.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) {
			auto& vec = binding_imgs[sb.binding];
			vec.reserve(sb.count);
			for (uint32_t i = 0; i < sb.count; i++) {
				ImageConfig ic = findImageCfg(sb, i);
				FormatInfo  fi = ParseFormat(ic.format);
				VkImageUsageFlags usage = (sb.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
				                              ? VK_IMAGE_USAGE_STORAGE_BIT
				                              : VK_IMAGE_USAGE_SAMPLED_BIT;
				Img im       = MakeImg(fi, ic.width, ic.height, ic.layers, ic.mips, usage, ic.is_array, ic.is_3d);
				im.binding   = sb.binding;
				im.index     = i;
				im.is_output = ic.is_output;
				im.clear_u32 = ic.clear_u32;
				if (!im.is_output) {
					FillImage(im, ic, shared_rng);
				} else {
					im.readback = MakeBuf(size_t(im.w) * im.h * im.layers * im.fi.bpp, true);
					output_imgs.push_back({sb.binding, i});
				}
				vec.push_back(im);
			}
		} else if (sb.type == VK_DESCRIPTOR_TYPE_SAMPLER) {
			auto& vec = binding_samps[sb.binding];
			vec.reserve(sb.count);
			for (uint32_t i = 0; i < sb.count; i++) {
				SamplerConfig sc {};
				sc.binding = sb.binding;
				for (int pass = 0; pass < 2; pass++) {
					for (const auto& c: cfg.samplers) {
						if (c.binding != sb.binding) continue;
						if ((pass == 0 && c.index == -1) || (pass == 1 && c.index == int(i))) sc = c;
					}
				}
				VkSamplerCreateInfo si {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
				VkFilter            flt = (ToLower(sc.filter) == "nearest") ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
				VkSamplerAddressMode am = (ToLower(sc.address) == "repeat") ? VK_SAMPLER_ADDRESS_MODE_REPEAT
				                                                            : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
				si.magFilter = si.minFilter = flt;
				si.mipmapMode               = (flt == VK_FILTER_NEAREST) ? VK_SAMPLER_MIPMAP_MODE_NEAREST
				                                                         : VK_SAMPLER_MIPMAP_MODE_LINEAR;
				si.addressModeU = si.addressModeV = si.addressModeW = am;
				si.maxLod                                           = sc.max_lod;
				if (sc.compare) {
					si.compareEnable = VK_TRUE;
					si.compareOp     = VK_COMPARE_OP_LESS_OR_EQUAL;
				}
				VkSampler s = VK_NULL_HANDLE;
				CHECK(vkCreateSampler(dev, &si, nullptr, &s));
				vec.push_back(s);
			}
		}
	}

	// 8. Build unified descriptor set layout, pipeline layout, and descriptor set
	std::vector<VkDescriptorSetLayoutBinding> layout_bindings;
	std::map<VkDescriptorType, uint32_t>      pool_counts;
	for (const auto& sb: merged) {
		if (sb.set != 0) continue;
		VkDescriptorSetLayoutBinding lb {};
		lb.binding         = sb.binding;
		lb.descriptorType  = sb.type;
		lb.descriptorCount = sb.count;
		lb.stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
		layout_bindings.push_back(lb);
		pool_counts[sb.type] += sb.count;
	}

	VkDescriptorSetLayoutCreateInfo dl {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	dl.bindingCount = uint32_t(layout_bindings.size());
	dl.pBindings    = layout_bindings.data();
	VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
	CHECK(vkCreateDescriptorSetLayout(dev, &dl, nullptr, &dsl));

	const uint32_t      push_size = std::max<uint32_t>(128, std::max(spv_a.push_const_bytes, spv_b.push_const_bytes));
	VkPushConstantRange pcr {VK_SHADER_STAGE_COMPUTE_BIT, 0, push_size};
	VkPipelineLayoutCreateInfo plci {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	plci.setLayoutCount         = 1;
	plci.pSetLayouts            = &dsl;
	plci.pushConstantRangeCount = (spv_a.push_const_bytes > 0 || spv_b.push_const_bytes > 0) ? 1u : 0u;
	plci.pPushConstantRanges    = &pcr;
	VkPipelineLayout pl         = VK_NULL_HANDLE;
	CHECK(vkCreatePipelineLayout(dev, &plci, nullptr, &pl));

	std::vector<VkDescriptorPoolSize> pool_sizes;
	for (const auto& [t, c]: pool_counts) pool_sizes.push_back({t, c});
	VkDescriptorPoolCreateInfo dpci {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	dpci.maxSets       = 1;
	dpci.poolSizeCount = uint32_t(pool_sizes.size());
	dpci.pPoolSizes    = pool_sizes.data();
	VkDescriptorPool dp = VK_NULL_HANDLE;
	CHECK(vkCreateDescriptorPool(dev, &dpci, nullptr, &dp));

	VkDescriptorSetAllocateInfo dsai {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
	dsai.descriptorPool     = dp;
	dsai.descriptorSetCount = 1;
	dsai.pSetLayouts        = &dsl;
	VkDescriptorSet ds      = VK_NULL_HANDLE;
	CHECK(vkAllocateDescriptorSets(dev, &dsai, &ds));

	// Prepare descriptor writes (keep backing arrays alive until vkUpdateDescriptorSets)
	std::vector<std::vector<VkDescriptorBufferInfo>> buf_infos;
	std::vector<std::vector<VkDescriptorImageInfo>>  img_infos;
	std::vector<VkWriteDescriptorSet>                writes;
	buf_infos.reserve(merged.size());
	img_infos.reserve(merged.size());

	for (const auto& sb: merged) {
		if (sb.set != 0) continue;
		VkWriteDescriptorSet w {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
		w.dstSet          = ds;
		w.dstBinding      = sb.binding;
		w.descriptorCount = sb.count;
		w.descriptorType  = sb.type;

		if (sb.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
			buf_infos.emplace_back();
			auto& bi = buf_infos.back();
			if (sb.binding == 0) {
				for (uint32_t i = 0; i < sb.count; i++) bi.push_back({dbuf[i].buf, 0, dbuf[i].size});
			} else if (sb.binding == 50) {
				bi.push_back({gds.buf, 0, gds.size});
			} else if (cfg.binding_map.count(sb.binding)) {
				uint32_t ci = cfg.binding_map[sb.binding];
				bi.push_back({dbuf[ci].buf, 0, dbuf[ci].size});
			} else {
				Buf dummy = MakeBuf(64, true);
				std::memset(dummy.map, 0, 64);
				for (uint32_t i = 0; i < sb.count; i++) bi.push_back({dummy.buf, 0, 64});
			}
			w.pBufferInfo = bi.data();
		} else if (sb.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
			buf_infos.emplace_back();
			auto& bi = buf_infos.back();
			for (uint32_t i = 0; i < sb.count; i++) bi.push_back({ubo.buf, 0, ubo.size});
			w.pBufferInfo = bi.data();
		} else if (sb.type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || sb.type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) {
			img_infos.emplace_back();
			auto& ii = img_infos.back();
			for (const auto& im: binding_imgs[sb.binding]) {
				ii.push_back({VK_NULL_HANDLE, im.view, VK_IMAGE_LAYOUT_GENERAL});
			}
			w.pImageInfo = ii.data();
		} else if (sb.type == VK_DESCRIPTOR_TYPE_SAMPLER) {
			img_infos.emplace_back();
			auto& ii = img_infos.back();
			for (VkSampler s: binding_samps[sb.binding]) {
				ii.push_back({s, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED});
			}
			w.pImageInfo = ii.data();
		} else {
			continue;
		}
		writes.push_back(w);
	}
	vkUpdateDescriptorSets(dev, uint32_t(writes.size()), writes.data(), 0, nullptr);

	// 9. Compile pipelines A and B & print driver statistics
	std::printf("\n=== Pipeline Statistics ===\n");
	VkPipeline pipes[2] {};
	const std::vector<uint32_t>* codes[2] = {&code_a, &code_b};
	const SpvModuleInfo*         infos[2] = {&spv_a, &spv_b};
	for (int k = 0; k < 2; k++) {
		VkShaderModuleCreateInfo smci {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
		smci.codeSize = codes[k]->size() * 4;
		smci.pCode    = codes[k]->data();
		VkShaderModule sm = VK_NULL_HANDLE;
		CHECK(vkCreateShaderModule(dev, &smci, nullptr, &sm));

		VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rss {
		    VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO};
		rss.requiredSubgroupSize = cfg.subgroup_size;

		VkComputePipelineCreateInfo cci {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
		cci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		cci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
		cci.stage.module = sm;
		cci.stage.pName  = infos[k]->entry_name.c_str();
		if (cfg.subgroup_size > 0 && en_13.subgroupSizeControl) {
			cci.stage.pNext = &rss;
			if (cfg.require_full_subgroups && en_13.computeFullSubgroups) {
				cci.stage.flags = VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT;
			}
		}
		cci.layout = pl;
		if (have_exe && en_exe.pipelineExecutableInfo) {
			cci.flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
		}
		CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cci, nullptr, &pipes[k]));

		if (have_exe && en_exe.pipelineExecutableInfo && vkGetPipelineExecutableStatisticsKHR) {
			VkPipelineExecutableInfoKHR ei {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
			ei.pipeline  = pipes[k];
			uint32_t cnt = 0;
			vkGetPipelineExecutableStatisticsKHR(dev, &ei, &cnt, nullptr);
			std::vector<VkPipelineExecutableStatisticKHR> st(cnt, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
			vkGetPipelineExecutableStatisticsKHR(dev, &ei, &cnt, st.data());
			std::printf("%s:", k == 0 ? "A" : "B");
			for (const auto& x: st) {
				if (x.format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR)
					std::printf(" %s=%llu", x.name, (unsigned long long)x.value.u64);
				else if (x.format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR)
					std::printf(" %s=%lld", x.name, (long long)x.value.i64);
				else if (x.format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR)
					std::printf(" %s=%.3f", x.name, x.value.f64);
			}
			std::printf("\n");
		}
	}

	// 10. Restore & dispatch helpers
	auto restore = [&]() {
		if (use_dirty_track) {
			for (uint32_t i: written_bufs) std::memset(dirty_bitmap[i].map, 0, dirty_bitmap[i].size);
		}
		for (uint32_t i: written_bufs) {
			VkBufferCopy c {0, 0, dbuf[i].size};
			vkCmdCopyBuffer(cmd, hbuf[i].buf, dbuf[i].buf, 1, &c);
		}
		if (has_gds) {
			VkBufferCopy g {0, 0, 65536};
			vkCmdCopyBuffer(cmd, gdsh.buf, gds.buf, 1, &g);
		}
		for (const auto& [b, idx]: output_imgs) {
			const Img&              im = binding_imgs[b][idx];
			VkClearColorValue       cv {};
			cv.uint32[0] = cv.uint32[1] = cv.uint32[2] = cv.uint32[3] = im.clear_u32;
			VkImageSubresourceRange rg {VK_IMAGE_ASPECT_COLOR_BIT, 0, im.mips, 0, im.layers};
			vkCmdClearColorImage(cmd, im.img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rg);
		}
		Barrier();
	};

	auto record = [&](int k) {
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipes[k]);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
		if (plci.pushConstantRangeCount > 0) {
			vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, std::min<uint32_t>(128, push_size), pc);
		}
		vkCmdDispatch(cmd, groups[0], groups[1], groups[2]);
	};

	// 11. Run A, A, B, B from identical restored inputs
	struct RunOutput {
		std::map<uint32_t, std::vector<uint32_t>>                 bufs;
		std::map<uint32_t, std::vector<uint32_t>>                 dirty_bits;
		std::map<std::pair<uint32_t, uint32_t>, std::vector<uint8_t>> imgs;
		uint32_t                                                  gds_head[4] {};
	};
	RunOutput res[4];

	for (int r = 0; r < 4; r++) {
		Begin();
		restore();
		record(r / 2);
		Barrier();
		for (uint32_t i: written_bufs) {
			VkBufferCopy c {0, 0, rbuf[i].size};
			vkCmdCopyBuffer(cmd, dbuf[i].buf, rbuf[i].buf, 1, &c);
		}
		for (const auto& [b, idx]: output_imgs) {
			const Img&        im = binding_imgs[b][idx];
			VkBufferImageCopy c {};
			c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, im.layers};
			c.imageExtent      = {im.w, im.h, 1};
			vkCmdCopyImageToBuffer(cmd, im.img, VK_IMAGE_LAYOUT_GENERAL, im.readback.buf, 1, &c);
		}
		if (has_gds) {
			VkBufferCopy g {0, 0, 16};
			vkCmdCopyBuffer(cmd, gds.buf, gdsr.buf, 1, &g);
		}
		Submit();

		for (uint32_t i: written_bufs) {
			res[r].bufs[i].resize(rbuf[i].size / 4);
			std::memcpy(res[r].bufs[i].data(), rbuf[i].map, rbuf[i].size);
			if (use_dirty_track) {
				res[r].dirty_bits[i].resize(dirty_bitmap[i].size / 4);
				std::memcpy(res[r].dirty_bits[i].data(), dirty_bitmap[i].map, dirty_bitmap[i].size);
			}
		}
		for (const auto& [b, idx]: output_imgs) {
			const Img& im = binding_imgs[b][idx];
			auto&      v  = res[r].imgs[{b, idx}];
			v.resize(im.readback.size);
			std::memcpy(v.data(), im.readback.map, im.readback.size);
		}
		if (has_gds) {
			std::memcpy(res[r].gds_head, gdsr.map, 16);
		}
	}

	// Print A write coverage summary
	std::printf("\n=== Output Coverage (A) ===\n");
	for (const auto& [b, idx]: output_imgs) {
		const Img&    im     = binding_imgs[b][idx];
		const auto&   raw    = res[0].imgs[{b, idx}];
		const size_t  texels = size_t(im.w) * im.h * im.layers;
		uint64_t      wrote = 0, nans = 0;
		if (im.fi.is_float && !im.fi.is_half) {
			const auto* p = reinterpret_cast<const uint32_t*>(raw.data());
			for (size_t t = 0; t < texels; t++) {
				const uint32_t u0 = p[t * im.fi.channels];
				if (u0 != im.clear_u32) {
					wrote++;
					if (IsNanF32(u0)) nans++;
				}
			}
		} else if (im.fi.is_half) {
			const uint16_t clr16 = uint16_t(im.clear_u32 & 0xffffu);
			const auto*    p     = reinterpret_cast<const uint16_t*>(raw.data());
			for (size_t t = 0; t < texels; t++) {
				bool chg = false;
				for (uint32_t c = 0; c < im.fi.channels; c++) {
					if (p[t * im.fi.channels + c] != clr16) chg = true;
				}
				if (chg) {
					wrote++;
					if (IsNanF16(p[t * im.fi.channels])) nans++;
				}
			}
		} else {
			const auto* p = reinterpret_cast<const uint32_t*>(raw.data());
			for (size_t t = 0; t < texels; t++) {
				if (p[t * im.fi.channels] != im.clear_u32) wrote++;
			}
		}
		std::printf("image %u[%u] (%ux%u %s): A wrote %llu / %zu texels (%llu NaN)\n",
		            b, idx, im.w, im.h, im.fi.name.c_str(), (unsigned long long)wrote, texels, (unsigned long long)nans);
	}
	for (uint32_t i: written_bufs) {
		uint64_t chg = 0;
		for (size_t w = 0; w < buf_data[i].size(); w++) chg += (res[0].bufs[i][w] != buf_data[i][w]);
		std::printf("buffer %u: A changed %llu / %zu dwords\n", i, (unsigned long long)chg, buf_data[i].size());
	}
	if (has_gds) {
		std::printf("GDS: A gds[0..1] = %u, %u\n", res[0].gds_head[0], res[0].gds_head[1]);
	}

	// 12. Comparison function for (A vs A), (B vs B), (A vs B)
	struct CompareSummary {
		uint64_t exact_diffs = 0;
		uint64_t tol_exceeds = 0;
		uint64_t max_ulp     = 0;
		double   max_abs     = 0.0;
		double   max_rel     = 0.0;
	};

	auto compareRuns = [&](int rx, int ry, const char* label, const ToleranceConfig& tol) -> CompareSummary {
		std::printf("\n-- %s\n", label);
		CompareSummary sum {};

		// Compare output images
		for (const auto& [b, idx]: output_imgs) {
			const Img&   im     = binding_imgs[b][idx];
			const auto&  va     = res[rx].imgs[{b, idx}];
			const auto&  vb     = res[ry].imgs[{b, idx}];
			const size_t texels = size_t(im.w) * im.h * im.layers;
			const uint32_t C    = im.fi.channels;

			FloatDiffStats total_st {};
			FloatDiffStats ch_st[4] {};
			uint64_t       lit_channels = 0;
			uint32_t       shown        = 0;

			if (im.fi.is_float && !im.fi.is_half) {
				const auto* pa = reinterpret_cast<const uint32_t*>(va.data());
				const auto* pb = reinterpret_cast<const uint32_t*>(vb.data());
				for (size_t t = 0; t < texels; t++) {
					for (uint32_t c = 0; c < C; c++) {
						const uint32_t a = pa[t * C + c], bb = pb[t * C + c];
						total_st.total_elems++;
						ch_st[c].total_elems++;
						if (a != im.clear_u32 || bb != im.clear_u32) lit_channels++;
						if (a == bb) continue;
						if (tol.nan_equal_nan && IsNanF32(a) && IsNanF32(bb)) continue;

						const double   fa  = F32(a), fb = F32(bb);
						const uint64_t ulp = (IsNanF32(a) || IsNanF32(bb)) ? UINT64_MAX : UlpDiffF32(a, bb);
						AccumulateFloatDiff(total_st, fa, fb, ulp, tol);
						AccumulateFloatDiff(ch_st[c], fa, fb, ulp, tol);
						if (shown < tol.max_print_diffs && ulp >= tol.min_print_ulp) {
							shown++;
							const size_t px = t % im.w, py = (t / im.w) % im.h;
							std::printf("  img %u[%u] at (%zu,%zu).%u: %08x (%g) vs %08x (%g) [ulp=%llu]\n",
							            b, idx, px, py, c, a, fa, bb, fb, (unsigned long long)ulp);
						}
					}
				}
			} else if (im.fi.is_half) {
				const uint16_t clr16 = uint16_t(im.clear_u32 & 0xffffu);
				const auto*    pa    = reinterpret_cast<const uint16_t*>(va.data());
				const auto*    pb    = reinterpret_cast<const uint16_t*>(vb.data());
				for (size_t t = 0; t < texels; t++) {
					for (uint32_t c = 0; c < C; c++) {
						const uint16_t a = pa[t * C + c], bb = pb[t * C + c];
						total_st.total_elems++;
						ch_st[c].total_elems++;
						if (a != clr16 || bb != clr16) lit_channels++;
						if (a == bb) continue;
						if (tol.nan_equal_nan && IsNanF16(a) && IsNanF16(bb)) continue;

						const double   fa  = FromHalf(a), fb = FromHalf(bb);
						const uint64_t ulp = (IsNanF16(a) || IsNanF16(bb)) ? UINT64_MAX : UlpDiffF16(a, bb);
						AccumulateFloatDiff(total_st, fa, fb, ulp, tol);
						AccumulateFloatDiff(ch_st[c], fa, fb, ulp, tol);
						if (shown < tol.max_print_diffs) {
							shown++;
							const size_t px = t % im.w, py = (t / im.w) % im.h;
							std::printf("  img %u[%u] at (%zu,%zu).%u: %04x (%g) vs %04x (%g) [ulp=%llu]\n",
							            b, idx, px, py, c, a, fa, bb, fb, (unsigned long long)ulp);
						}
					}
				}
			} else {
				const auto* pa = reinterpret_cast<const uint32_t*>(va.data());
				const auto* pb = reinterpret_cast<const uint32_t*>(vb.data());
				for (size_t t = 0; t < texels; t++) {
					for (uint32_t c = 0; c < C; c++) {
						const uint32_t a = pa[t * C + c], bb = pb[t * C + c];
						total_st.total_elems++;
						ch_st[c].total_elems++;
						if (a != im.clear_u32 || bb != im.clear_u32) lit_channels++;
						if (a == bb) continue;
						total_st.diff_elems++;
						total_st.tol_exceeds++;
						ch_st[c].diff_elems++;
						ch_st[c].tol_exceeds++;
						if (shown < tol.max_print_diffs) {
							shown++;
							const size_t px = t % im.w, py = (t / im.w) % im.h;
							std::printf("  img %u[%u] at (%zu,%zu).%u: %08x vs %08x\n", b, idx, px, py, c, a, bb);
						}
					}
				}
			}

			const double lit_pct = lit_channels > 0 ? (100.0 * double(total_st.diff_elems) / double(lit_channels)) : 0.0;
			std::printf("img %u[%u] (%s): %llu diff (%.2f%% of %llu lit ch), ulp[1=%llu, 2-3=%llu, 4+=%llu, nan/inf=%llu], "
			            "max_abs=%g, max_rel=%g, exceed_tol=%llu\n",
			            b, idx, im.fi.name.c_str(), (unsigned long long)total_st.diff_elems, lit_pct,
			            (unsigned long long)lit_channels, (unsigned long long)total_st.ulp_1,
			            (unsigned long long)total_st.ulp_2_3, (unsigned long long)total_st.ulp_4_plus,
			            (unsigned long long)total_st.nan_inf, total_st.max_abs, total_st.max_rel,
			            (unsigned long long)total_st.tol_exceeds);
			if (total_st.diff_elems > 0 && C > 1) {
				for (uint32_t c = 0; c < C; c++) {
					std::printf("    ch%u: diff=%llu (ulp 1=%llu, 2-3=%llu, 4+=%llu) max_abs=%g max_rel=%g exceed=%llu\n",
					            c, (unsigned long long)ch_st[c].diff_elems, (unsigned long long)ch_st[c].ulp_1,
					            (unsigned long long)ch_st[c].ulp_2_3, (unsigned long long)ch_st[c].ulp_4_plus,
					            ch_st[c].max_abs, ch_st[c].max_rel, (unsigned long long)ch_st[c].tol_exceeds);
				}
			}
			const double diff_frac = lit_channels > 0 ? (double(total_st.diff_elems) / double(lit_channels)) : 0.0;
			sum.exact_diffs += total_st.diff_elems;
			sum.tol_exceeds += total_st.tol_exceeds;
			if (diff_frac > tol.max_differing_fraction) sum.tol_exceeds++;
			sum.max_ulp = std::max(sum.max_ulp, total_st.max_ulp);
			sum.max_abs = std::max(sum.max_abs, total_st.max_abs);
			sum.max_rel = std::max(sum.max_rel, total_st.max_rel);
		}

		// Compare written buffers
		for (uint32_t i: written_bufs) {
			const auto& va = res[rx].bufs[i];
			const auto& vb = res[ry].bufs[i];
			std::vector<BufferCompareRule> rules;
			for (const auto& r: cfg.buffer_compare) {
				if (r.buffer == i) rules.push_back(r);
			}
			if (rules.empty()) {
				BufferCompareRule def {};
				def.buffer           = i;
				def.mode             = "exact";
				def.from_push_offset = false;
				rules.push_back(def);
			}

			for (const auto& rule: rules) {
				const size_t base_dw = (rule.from_push_offset ? (buf_off[i] / 4) : 0) + rule.offset_dwords;
				const size_t end_dw  = (rule.count_dwords > 0) ? std::min(va.size(), base_dw + rule.count_dwords) : va.size();
				const std::string mode = ToLower(rule.mode);

				if (mode == "sorted_multiset") {
					const size_t stride = std::max<size_t>(1, rule.stride_dwords);
					const size_t elems  = (end_dw > base_dw) ? ((end_dw - base_dw) / stride) : 0;
					std::vector<std::vector<uint32_t>> sa(elems), sb(elems);
					for (size_t e = 0; e < elems; e++) {
						sa[e].assign(va.begin() + base_dw + e * stride, va.begin() + base_dw + (e + 1) * stride);
						sb[e].assign(vb.begin() + base_dw + e * stride, vb.begin() + base_dw + (e + 1) * stride);
					}
					std::sort(sa.begin(), sa.end());
					std::sort(sb.begin(), sb.end());
					uint64_t diff = 0;
					for (size_t e = 0; e < elems; e++) {
						if (sa[e] != sb[e]) diff++;
					}
					std::printf("b%u[%zu..%zu) sorted_multiset (stride=%zu): %s (%llu differing sorted elements)\n",
					            i, base_dw, end_dw, stride, diff == 0 ? "SAME" : "DIFFERS", (unsigned long long)diff);
					sum.exact_diffs += diff;
					sum.tol_exceeds += diff;
				} else if (mode == "counters_only") {
					uint64_t diff = 0;
					if (!rule.counter_dwords.empty()) {
						for (uint32_t dw: rule.counter_dwords) {
							const size_t idx_dw = base_dw + dw;
							if (idx_dw < va.size() && va[idx_dw] != vb[idx_dw]) {
								diff++;
								std::printf("  b%u counter[%u]: %u vs %u\n", i, dw, va[idx_dw], vb[idx_dw]);
							}
						}
					} else {
						uint64_t nza = 0, nzb = 0;
						for (size_t w = base_dw; w < end_dw; w++) {
							nza += (va[w] != 0);
							nzb += (vb[w] != 0);
						}
						if (nza != nzb) diff = 1;
						std::printf("b%u[%zu..%zu) counters_only: nonzero %llu vs %llu\n",
						            i, base_dw, end_dw, (unsigned long long)nza, (unsigned long long)nzb);
					}
					std::printf("b%u counters_only: %s (%llu mismatches)\n", i, diff == 0 ? "SAME" : "DIFFERS", (unsigned long long)diff);
					sum.exact_diffs += diff;
					sum.tol_exceeds += diff;
				} else {
					FloatDiffStats st {};
					uint32_t       shown = 0;
					for (size_t w = base_dw; w < end_dw; w++) {
						const uint32_t a = va[w], bb = vb[w];
						st.total_elems++;
						if (a == bb) continue;
						if (tol.nan_equal_nan && IsNanF32(a) && IsNanF32(bb)) continue;
						const double   fa  = F32(a), fb = F32(bb);
						const uint64_t ulp = (IsNanF32(a) || IsNanF32(bb)) ? UINT64_MAX : UlpDiffF32(a, bb);
						AccumulateFloatDiff(st, fa, fb, ulp, tol);
						if (shown < tol.max_print_diffs) {
							shown++;
							std::printf("  b%u dword %zu: %08x (%g) vs %08x (%g) [ulp=%llu]\n",
							            i, w, a, fa, bb, fb, (unsigned long long)ulp);
						}
					}
					std::printf("b%u[%zu..%zu) %s: %llu dwords differ, ulp[1=%llu, 2-3=%llu, 4+=%llu], max_abs=%g, max_rel=%g, exceed=%llu\n",
					            i, base_dw, end_dw, mode.c_str(), (unsigned long long)st.diff_elems,
					            (unsigned long long)st.ulp_1, (unsigned long long)st.ulp_2_3,
					            (unsigned long long)st.ulp_4_plus, st.max_abs, st.max_rel,
					            (unsigned long long)st.tol_exceeds);
					if (mode != "ignore") {
						sum.exact_diffs += st.diff_elems;
						sum.tol_exceeds += st.tol_exceeds;
						sum.max_ulp = std::max(sum.max_ulp, st.max_ulp);
						sum.max_abs = std::max(sum.max_abs, st.max_abs);
						sum.max_rel = std::max(sum.max_rel, st.max_rel);
					}
				}
			}

			if (use_dirty_track) {
				const bool same_bits = (res[rx].dirty_bits[i] == res[ry].dirty_bits[i]);
				uint64_t   pa = 0, pb = 0;
				for (uint32_t w: res[rx].dirty_bits[i]) pa += std::popcount(w);
				for (uint32_t w: res[ry].dirty_bits[i]) pb += std::popcount(w);
				std::printf("b%u dirty bitmap: %s (bits %llu vs %llu)\n",
				            i, same_bits ? "SAME" : "DIFFERS", (unsigned long long)pa, (unsigned long long)pb);
				if (!same_bits && tol.check_dirty_bitmaps) {
					sum.exact_diffs++;
					sum.tol_exceeds++;
				}
			}
		}

		if (has_gds) {
			const bool gsame = (res[rx].gds_head[1] == res[ry].gds_head[1]);
			std::printf("GDS gds[1]: %u vs %u (%s)\n", res[rx].gds_head[1], res[ry].gds_head[1], gsame ? "SAME" : "DIFFERS");
		}
		return sum;
	};

	ToleranceConfig exact_tol {};
	exact_tol.nan_equal_nan   = cfg.tol.nan_equal_nan;
	exact_tol.max_print_diffs = cfg.tol.max_print_diffs;
	exact_tol.min_print_ulp = cfg.tol.min_print_ulp;

	const auto aa = compareRuns(0, 1, "A vs A (determinism)", exact_tol);
	const auto bb = compareRuns(2, 3, "B vs B (determinism)", exact_tol);
	const auto ab = compareRuns(0, 2, "A vs B (correctness)", cfg.tol);

	// 13. GPU Timestamp Timing
	std::printf("\n=== GPU Timing ===\n");
	VkQueryPoolCreateInfo qpci {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
	qpci.queryType  = VK_QUERY_TYPE_TIMESTAMP;
	qpci.queryCount = 4;
	VkQueryPool qp  = VK_NULL_HANDLE;
	CHECK(vkCreateQueryPool(dev, &qpci, nullptr, &qp));

	std::vector<double> ms[2];
	for (int r = 0; r < runs; r++) {
		Begin();
		vkCmdResetQueryPool(cmd, qp, 0, 4);
		for (int k = 0; k < 2; k++) {
			restore();
			vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 2 * k);
			record(k);
			vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 2 * k + 1);
			Barrier();
		}
		Submit();
		uint64_t ts[4] {};
		CHECK(vkGetQueryPoolResults(dev, qp, 0, 4, sizeof(ts), ts, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
		for (int k = 0; k < 2; k++) {
			ms[k].push_back((ts[2 * k + 1] - ts[2 * k]) * props.limits.timestampPeriod * 1e-6);
		}
	}
	double med[2] = {0.0, 0.0};
	for (int k = 0; k < 2; k++) {
		std::sort(ms[k].begin(), ms[k].end());
		med[k] = ms[k][ms[k].size() / 2];
		std::printf("%s: median %.3f ms  min %.3f ms  (%d runs)\n", k == 0 ? "A" : "B", med[k], ms[k][0], runs);
	}
	const double speedup = (med[1] > 0.0) ? (med[0] / med[1]) : 0.0;

	// 14. One-line Verdict & Exit Code
	const bool det_ok = cfg.tol.allow_nondeterminism || (aa.exact_diffs == 0 && bb.exact_diffs == 0);
	const bool ab_ok  = (ab.tol_exceeds == 0);
	const bool match  = det_ok && ab_ok;

	std::printf("\nVERDICT: %s | A/A=%s (%llu) B/B=%s (%llu) | A vs B: %llu diff (%llu exceed tol, max_ulp=%llu, max_rel=%g) | speedup=%.2fx\n",
	            match ? "MATCH" : "MISMATCH",
	            aa.exact_diffs == 0 ? "exact" : "nondet", (unsigned long long)aa.exact_diffs,
	            bb.exact_diffs == 0 ? "exact" : "nondet", (unsigned long long)bb.exact_diffs,
	            (unsigned long long)ab.exact_diffs, (unsigned long long)ab.tol_exceeds,
	            (unsigned long long)ab.max_ulp, ab.max_rel, speedup);
	return match ? 0 : 2;
}
