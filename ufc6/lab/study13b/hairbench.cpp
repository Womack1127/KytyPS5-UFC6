#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <random>
#include <bit>
#include <string>
#include <vector>

#define FN(x) static PFN_##x x;
#define VKFNS                                                                                                   \
	FN(vkCreateDevice) FN(vkEnumeratePhysicalDevices) FN(vkGetPhysicalDeviceProperties)                         \
	FN(vkGetPhysicalDeviceMemoryProperties) FN(vkGetPhysicalDeviceQueueFamilyProperties) FN(vkGetDeviceQueue)   \
	FN(vkCreateBuffer) FN(vkGetBufferMemoryRequirements) FN(vkAllocateMemory) FN(vkBindBufferMemory)            \
	FN(vkMapMemory) FN(vkCreateImage) FN(vkGetImageMemoryRequirements) FN(vkBindImageMemory)                    \
	FN(vkCreateImageView) FN(vkCreateSampler) FN(vkCreateDescriptorSetLayout) FN(vkCreatePipelineLayout)        \
	FN(vkCreateShaderModule) FN(vkCreateComputePipelines) FN(vkCreateDescriptorPool)                            \
	FN(vkAllocateDescriptorSets) FN(vkUpdateDescriptorSets) FN(vkCreateCommandPool)                            \
	FN(vkAllocateCommandBuffers) FN(vkBeginCommandBuffer) FN(vkEndCommandBuffer) FN(vkQueueSubmit)              \
	FN(vkQueueWaitIdle) FN(vkCmdBindPipeline) FN(vkCmdBindDescriptorSets) FN(vkCmdPushConstants)                \
	FN(vkCmdDispatch) FN(vkCmdPipelineBarrier) FN(vkCmdCopyBufferToImage) FN(vkCmdFillBuffer)                   \
	FN(vkCmdCopyBuffer) FN(vkCreateQueryPool) FN(vkCmdResetQueryPool) FN(vkCmdWriteTimestamp)                   \
	FN(vkGetQueryPoolResults) FN(vkResetCommandBuffer) FN(vkGetPhysicalDeviceFeatures2)                         \
	FN(vkGetPipelineExecutablePropertiesKHR) FN(vkGetPipelineExecutableStatisticsKHR)                          \
	FN(vkGetBufferDeviceAddress) FN(vkCmdClearColorImage) FN(vkCmdCopyImageToBuffer) \
	FN(vkCreateFence) FN(vkDestroyFence) FN(vkResetFences) FN(vkWaitForFences)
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

static VkDevice         dev;
static VkPhysicalDevice phys;
static VkQueue          queue;
static VkCommandBuffer  cmd;
static VkFence          submit_fence;
static VkPhysicalDeviceMemoryProperties memprops;

static uint32_t MemType(uint32_t bits, VkMemoryPropertyFlags want) {
	for (uint32_t i = 0; i < memprops.memoryTypeCount; i++)
		if ((bits & (1u << i)) && (memprops.memoryTypes[i].propertyFlags & want) == want) return i;
	std::fprintf(stderr, "no memory type\n");
	std::exit(1);
}

struct Buf {
	VkBuffer buf;
	void*    map;
	size_t   size;
	uint64_t addr;
};
// `bda`: device-addressable (the dirty-track table and bitmaps, read through push words 8-9).
static Buf MakeBuf(size_t size, bool host, bool bda = false) {
	Buf                b {};
	VkBufferCreateInfo ci {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	ci.size  = size;
	ci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
	           (bda ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0u);
	CHECK(vkCreateBuffer(dev, &ci, nullptr, &b.buf));
	VkMemoryRequirements mr;
	vkGetBufferMemoryRequirements(dev, b.buf, &mr);
	VkMemoryAllocateFlagsInfo flags {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
	flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
	VkMemoryAllocateInfo ai {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.pNext           = bda ? &flags : nullptr;
	ai.allocationSize  = mr.size;
	ai.memoryTypeIndex = MemType(mr.memoryTypeBits, host ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
	                                                     : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	VkDeviceMemory mem;
	CHECK(vkAllocateMemory(dev, &ai, nullptr, &mem));
	CHECK(vkBindBufferMemory(dev, b.buf, mem, 0));
	if (host) CHECK(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &b.map));
	b.size = size;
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
static bool Submit(uint64_t timeout_ms = 0, const char* tag = nullptr) {
	CHECK(vkEndCommandBuffer(cmd));
	CHECK(vkResetFences(dev, 1, &submit_fence));
	VkSubmitInfo si {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	si.commandBufferCount = 1;
	si.pCommandBuffers    = &cmd;
	CHECK(vkQueueSubmit(queue, 1, &si, submit_fence));
	const uint64_t ns = (timeout_ms > 0) ? (timeout_ms * 1000000ULL) : UINT64_MAX;
	const VkResult wr = vkWaitForFences(dev, 1, &submit_fence, VK_TRUE, ns);
	if (wr == VK_TIMEOUT) {
		std::fprintf(stderr, "HANG DETECTED: %s timed out after %llu ms (skipping vkQueueWaitIdle)\n",
		             tag ? tag : "dispatch", (unsigned long long)timeout_ms);
		std::fflush(stderr);
		return false;
	}
	if (wr == VK_ERROR_DEVICE_LOST) {
		std::fprintf(stderr, "DEVICE LOST during %s (likely GPU hang / TDR)\n", tag ? tag : "dispatch");
		std::fflush(stderr);
		return false;
	}
	CHECK(wr);
	return true;
}
static void Barrier() {
	VkMemoryBarrier mb {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
	mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0,
	                     nullptr, 0, nullptr);
}
static std::vector<uint32_t> ReadSpv(const char* path) {
	std::ifstream     f(path, std::ios::binary);
	std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	if (b.size() < 20 || b.size() % 4) {
		std::fprintf(stderr, "bad spv %s\n", path);
		std::exit(1);
	}
	std::vector<uint32_t> w(b.size() / 4);
	std::memcpy(w.data(), b.data(), b.size());
	return w;
}

static float F(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
static uint32_t U(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

// ---- hairbench: UFC 6 hair rasterizer 2ef93a49 (persistent workgroups), translation vs replacement ----
//   hairbench <a.spv> <b.spv> <dump dir> <dispatch n> <log with push-words> [groups] [runs] [depth: rand|zero]
// Inputs: <dump dir>\2ef93a49dbbed099_<n>_b<i>.bin and "push-words: cs 2ef93a49dbbed099 #<n>:" of the same run.
// Not dumped, made up the same for both: the GDS tile count (longest prefix of valid tiles in b2), the scene
// depth image_3[0] (random or zero). The original races (workgroups claim tiles from GDS, 4 waves append
// fragments and splice per-pixel lists through LDS atomics), so each shader runs twice: A-A and B-B give the
// noise, A-B the difference. Outputs: images 31[0] (rgba16f), 31[1] (r32f), 36[0] (r32ui), b10, b11 and their
// dirty bitmaps (table through push words 10-11, entry k at byte offset 256 * k). With groups=1 one workgroup
// takes every tile in order, so b10 per region compares as a sorted multiset and the bitmaps exactly.
static constexpr int NB = 12;
static constexpr uint32_t W = 2560, H = 1440;

static std::vector<uint32_t> ReadDump(const std::string& path) {
	std::ifstream     f(path, std::ios::binary);
	std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	std::vector<uint32_t> w((b.size() + 3) / 4, 0);
	std::memcpy(w.data(), b.data(), b.size());
	return w;
}

static bool ReadPush(const char* log, int n, uint32_t pc[32]) {
	std::ifstream f(log, std::ios::binary);
	std::string   line;
	const std::string key = "push-words: cs 2ef93a49dbbed099 #" + std::to_string(n) + ":";
	while (std::getline(f, line)) {
		const auto at = line.find(key);
		if (at == std::string::npos) continue;
		const char* p = line.c_str() + at + key.size();
		for (int i = 0; i < 32; i++) {
			char* end = nullptr;
			pc[i]     = uint32_t(std::strtoul(p, &end, 16));
			if (end == p) return false;
			p = end;
		}
		return true;
	}
	return false;
}

static float Half(uint16_t h) {
	const uint32_t s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023;
	float          v = e == 0 ? std::ldexp(float(m), -24) : e == 31 ? (m ? NAN : INFINITY) : std::ldexp(float(m | 1024), int(e) - 25);
	return s ? -v : v;
}

struct Img {
	VkImage     img;
	VkImageView view;
	VkFormat    fmt;
	uint32_t    bpp;
};
static Img MakeImg(VkFormat fmt, uint32_t bpp, VkImageUsageFlags usage) {
	Img               r {nullptr, nullptr, fmt, bpp};
	VkImageCreateInfo ci {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	ci.imageType   = VK_IMAGE_TYPE_2D;
	ci.format      = fmt;
	ci.extent      = {W, H, 1};
	ci.mipLevels   = 1;
	ci.arrayLayers = 1;
	ci.samples     = VK_SAMPLE_COUNT_1_BIT;
	ci.tiling      = VK_IMAGE_TILING_OPTIMAL;
	ci.usage       = usage | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	CHECK(vkCreateImage(dev, &ci, nullptr, &r.img));
	VkMemoryRequirements mr;
	vkGetImageMemoryRequirements(dev, r.img, &mr);
	VkMemoryAllocateInfo ai {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.allocationSize  = mr.size;
	ai.memoryTypeIndex = MemType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	VkDeviceMemory mem;
	CHECK(vkAllocateMemory(dev, &ai, nullptr, &mem));
	CHECK(vkBindImageMemory(dev, r.img, mem, 0));
	VkImageViewCreateInfo vi {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	vi.image            = r.img;
	vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
	vi.format           = fmt;
	vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	CHECK(vkCreateImageView(dev, &vi, nullptr, &r.view));
	return r;
}


static uint32_t BidxHost(uint32_t byte_off, uint32_t base_off) {
	constexpr uint32_t BCAP = 2147483392u;
	const uint32_t a = byte_off + base_off;
	return (std::min)((a >= base_off) ? a : BCAP, BCAP) >> 2;
}

static bool ParseFlagUInt(const std::string& flags, const char* key, uint32_t& out) {
	const std::string pat = std::string(key) + "=";
	const auto pos = flags.find(pat);
	if (pos == std::string::npos) return false;
	const char* p = flags.c_str() + pos + pat.size();
	char* end = nullptr;
	const unsigned long v = std::strtoul(p, &end, 10);
	if (end == p) return false;
	out = uint32_t(v);
	return true;
}

// Inspect buffer 11 linked-list pointers written during the dispatch (using dirty bitmap[11] to ignore untouched slots).
// Detects self-loops (next_slot == cur), multi-node cycles, and out-of-budget fragment links.
static uint64_t CheckB11Cycles(const uint32_t* b11, size_t b11_dwords, const uint32_t* bits11, size_t bits11_dwords,
                               const uint32_t* cb, const uint32_t pc[32], int groups, const char* label,
                               bool quiet_if_clean = false) {
	const uint32_t off_b11    = (pc[2] >> 24) & 255u;
	const uint32_t stride_b11 = (pc[7] >> 16) & 16383u;
	const uint32_t b11_base   = cb[32];
	const uint32_t b11_wg_stp = cb[34];
	const uint32_t budget     = cb[29];
	const uint32_t z_off      = 256u * 11u; // matches dirty-track table entry for buffer 11

	auto is_dirty = [&](uint32_t dw) -> bool {
		const uint32_t off = z_off + (dw << 2);
		const uint32_t wi  = off >> 7;
		if (wi >= bits11_dwords) return false;
		return ((bits11[wi] >> ((off >> 2) & 31u)) & 1u) != 0u;
	};

	const uint32_t num_slots = budget * 2u;
	std::vector<uint8_t>  state(num_slots, 0);
	std::vector<uint32_t> path;
	uint64_t dirty_slots = 0, self_loops = 0, cycles = 0, oob_links = 0;
	int shown = 0;

	for (int wg = 0; wg < groups; wg++) {
		const uint32_t origin = b11_base + uint32_t(wg) * b11_wg_stp;
		std::fill(state.begin(), state.end(), uint8_t(0));
		for (uint32_t slot = 0; slot < num_slots; slot++) {
			if (state[slot] != 0) continue;
			uint32_t dw = BidxHost((origin + slot) * stride_b11, off_b11);
			if (dw >= b11_dwords || !is_dirty(dw)) {
				state[slot] = 2;
				continue;
			}
			path.clear();
			uint32_t cur = slot;
			while (true) {
				state[cur] = 1;
				path.push_back(cur);
				dirty_slots++;
				const uint32_t val = b11[dw];
				if (val == 0xffffffffu) break;
				const uint32_t next_frag = val >> 12;
				const uint32_t next_hit  = val & 1u;
				const uint32_t next_slot = (next_frag << 1) | next_hit;
				if (next_slot >= num_slots) {
					oob_links++;
					if (shown < 8) {
						shown++;
						std::printf("  [b11 OOB] %s wg=%d slot=%u (frag=%u hit=%u) -> val=0x%08x (next_frag=%u >= budget=%u)\n",
						            label, wg, cur, cur >> 1, cur & 1u, val, next_frag, budget);
					}
					break;
				}
				if (next_slot == cur) {
					self_loops++;
					if (shown < 8) {
						shown++;
						std::printf("  [b11 SELF-LOOP] %s wg=%d slot=%u (frag=%u hit=%u) -> val=0x%08x\n",
						            label, wg, cur, cur >> 1, cur & 1u, val);
					}
					break;
				}
				if (state[next_slot] == 1) {
					cycles++;
					if (shown < 8) {
						shown++;
						size_t cyc_len = 0;
						for (size_t pi = path.size(); pi-- > 0;) {
							cyc_len++;
							if (path[pi] == next_slot) break;
						}
						std::printf("  [b11 CYCLE len=%zu] %s wg=%d slot=%u -> next_slot=%u (val=0x%08x)\n",
						            cyc_len, label, wg, cur, next_slot, val);
					}
					break;
				}
				if (state[next_slot] == 2) break;
				const uint32_t next_dw = BidxHost((origin + next_slot) * stride_b11, off_b11);
				if (next_dw >= b11_dwords || !is_dirty(next_dw)) break;
				cur = next_slot;
				dw  = next_dw;
			}
			for (uint32_t p: path) state[p] = 2;
		}
	}
	const uint64_t defects = self_loops + cycles + oob_links;
	if (!quiet_if_clean || defects != 0) {
		std::printf("b11 check (%s): %llu dirty slots, %llu self-loops, %llu cycles, %llu oob-links\n",
		            label, (unsigned long long)dirty_slots, (unsigned long long)self_loops,
		            (unsigned long long)cycles, (unsigned long long)oob_links);
	}
	return defects;
}

int main(int argc, char** argv) {
	if (argc < 6) {
		std::fprintf(stderr, "hairbench a.spv b.spv dumpdir n pushlog [groups] [runs] [flags: rand|zero|flat|big|stress[=N]|tilemult=M|timeout=MS|stress_both]\n");
		return 1;
	}
	const int         disp        = std::atoi(argv[4]);
	const int         groups      = argc > 6 ? std::atoi(argv[6]) : 144;
	const int         runs        = argc > 7 ? std::atoi(argv[7]) : 11;
	const std::string flags_str   = argc > 8 ? std::string(argv[8]) : std::string();
	const bool        zero        = flags_str.find("zero") != std::string::npos;
	// "flat": every hair colour (b9, rgba16f) set to 0.5 grey, alpha kept: then blend order cancels out
	// (two fragments in one slice give c*(a1 + a2 - a1*a2) either way), so what is left is not the race.
	const bool        flat        = flags_str.find("flat") != std::string::npos;
	const bool        stress_both = flags_str.find("stress_both") != std::string::npos;
	uint32_t          stress_iters = 0;
	if (!ParseFlagUInt(flags_str, "stress", stress_iters) && flags_str.find("stress") != std::string::npos) {
		stress_iters = 200;
	}
	uint32_t tile_mult = (stress_iters > 0) ? 16u : 1u;
	ParseFlagUInt(flags_str, "tilemult", tile_mult);
	if (tile_mult == 0) tile_mult = 1u;
	uint32_t timeout_ms = 1000u; // default 1s per-dispatch timeout (below Windows 2s TDR)
	ParseFlagUInt(flags_str, "timeout", timeout_ms);
	uint32_t   pc[32];
	if (!ReadPush(argv[5], disp, pc)) {
		std::fprintf(stderr, "no push-words line for #%d in %s\n", disp, argv[5]);
		return 1;
	}
	std::vector<uint32_t> data[NB];
	uint32_t              off[NB];
	for (int i = 0; i < NB; i++) {
		off[i] = (pc[i / 4] >> (8 * (i % 4))) & 255u;
		char name[64];
		std::snprintf(name, sizeof(name), "\\2ef93a49dbbed099_%d_b%d.bin", disp, i);
		auto d = ReadDump(std::string(argv[3]) + name);
		if (d.empty()) {
			std::fprintf(stderr, "missing dump b%d\n", i);
			return 1;
		}
		data[i].assign((off[i] + d.size() * 4 + 3) / 4, 0);
		std::memcpy(reinterpret_cast<uint8_t*>(data[i].data()) + off[i], d.data(), d.size() * 4);
	}
	// "big" (groups 1): fragment budget 4M instead of 32768, colour region at 0 and id region at 4.5M dwords of
	// b10, so no cluster runs out and which fragments are dropped no longer depends on append order.
	if (argc > 8 && std::string(argv[8]).find("big") != std::string::npos) {
		uint32_t* c = data[0].data() + off[0] / 4;
		c[29] = 4000000u, c[36] = 4500000u;
		std::printf("big budget: cb29 %u cb36 %u\n", c[29], c[36]);
	}
	if (flat)
		for (size_t w = off[9] / 4; w + 1 < data[9].size(); w += 2) {
			data[9][w]     = 0x38003800u;
			data[9][w + 1] = (data[9][w + 1] & 0xffff0000u) | 0x3800u;
		}
	// GDS tile count: the longest prefix of distinct tiles inside the grid with a cluster mask (the rest is stale)
	const uint32_t* cb = data[0].data() + off[0] / 4;
	const uint32_t  gw = cb[24], gh = cb[25];
	const uint32_t* t2 = data[2].data() + off[2] / 4;
	uint32_t        tiles = 0, dup = 0;
	std::vector<uint8_t> seen(size_t(gw) * gh, 0);
	while (2 * tiles + 1 < data[2].size() - off[2] / 4) {
		const uint32_t p = t2[2 * tiles], m = t2[2 * tiles + 1], x = p & 0x3fffu, y = (p >> 14) & 0x1fffu;
		if (m == 0 || x >= gw || y >= gh || seen[size_t(y) * gw + x]) break;   // a repeat: the stale tail
		seen[size_t(y) * gw + x] = 1;
		tiles++;
	}
	std::printf("dispatch #%d: grid %ux%u, %u tiles (%u repeated), %d groups, depth %s, groups in cb %u\n", disp, gw, gh,
	            tiles, dup, groups, zero ? "zero" : "random", cb[44]);
	HMODULE lib       = LoadLibraryA("vulkan-1.dll");
	gipa              = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");
	pvkCreateInstance = (PFN_vkCreateInstance)gipa(nullptr, "vkCreateInstance");
	VkApplicationInfo app {VK_STRUCTURE_TYPE_APPLICATION_INFO};
	app.apiVersion = VK_API_VERSION_1_3;
	VkInstanceCreateInfo ici {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
	ici.pApplicationInfo = &app;
	VkInstance inst;
	CHECK(pvkCreateInstance(&ici, nullptr, &inst));
#undef FN
#define FN(x) x = (PFN_##x)gipa(inst, #x);
	VKFNS
	uint32_t n = 0;
	vkEnumeratePhysicalDevices(inst, &n, nullptr);
	std::vector<VkPhysicalDevice> pds(n);
	vkEnumeratePhysicalDevices(inst, &n, pds.data());
	phys = pds[0];
	for (auto p: pds) {
		VkPhysicalDeviceProperties pr;
		vkGetPhysicalDeviceProperties(p, &pr);
		if (pr.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) phys = p;
	}
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(phys, &props);
	vkGetPhysicalDeviceMemoryProperties(phys, &memprops);
	std::printf("device %s\n", props.deviceName);

	VkPhysicalDeviceRobustness2FeaturesEXT rob {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
	rob.robustBufferAccess2 = VK_TRUE;
	rob.robustImageAccess2  = VK_TRUE;
	rob.nullDescriptor      = VK_TRUE;
	VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR exe {
	    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
	exe.pipelineExecutableInfo = VK_TRUE;
	exe.pNext                  = &rob;
	VkPhysicalDeviceVulkan13Features f13 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
	f13.subgroupSizeControl  = VK_TRUE;
	f13.computeFullSubgroups = VK_TRUE;
	f13.pNext                = &exe;
	VkPhysicalDeviceVulkan12Features f12 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
	f12.pNext               = &f13;
	f12.bufferDeviceAddress = VK_TRUE;
	f12.scalarBlockLayout   = VK_TRUE;
	f12.shaderFloat16       = VK_TRUE;
	VkPhysicalDeviceFeatures2 f2 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
	f2.features.robustBufferAccess                   = VK_TRUE;
	f2.features.shaderInt64                          = VK_TRUE;
	f2.features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
	f2.features.shaderStorageImageReadWithoutFormat  = VK_TRUE;
	f2.pNext                                         = &f12;
	float                   prio = 1.0f;
	VkDeviceQueueCreateInfo qci {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
	qci.queueCount       = 1;
	qci.pQueuePriorities = &prio;
	const char*        exts[] = {VK_EXT_ROBUSTNESS_2_EXTENSION_NAME, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME};
	VkDeviceCreateInfo dci {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
	dci.pNext                   = &f2;
	dci.queueCreateInfoCount    = 1;
	dci.pQueueCreateInfos       = &qci;
	dci.enabledExtensionCount   = 2;
	dci.ppEnabledExtensionNames = exts;
	CHECK(vkCreateDevice(phys, &dci, nullptr, &dev));
	vkGetDeviceQueue(dev, 0, 0, &queue);
	VkCommandPoolCreateInfo cpi {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
	cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	VkCommandPool pool;
	CHECK(vkCreateCommandPool(dev, &cpi, nullptr, &pool));
	VkCommandBufferAllocateInfo cai {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
	cai.commandPool        = pool;
	cai.commandBufferCount = 1;
	CHECK(vkAllocateCommandBuffers(dev, &cai, &cmd));
	VkFenceCreateInfo fci {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
	CHECK(vkCreateFence(dev, &fci, nullptr, &submit_fence));

	Buf dbuf[NB], hbuf[NB];
	for (int i = 0; i < NB; i++) {
		const size_t bytes = std::max<size_t>(data[i].size() * 4, 16);
		dbuf[i]            = MakeBuf(bytes, false);
		hbuf[i]            = MakeBuf(bytes, true);
		std::memcpy(hbuf[i].map, data[i].data(), data[i].size() * 4);
	}
	Buf ubo = MakeBuf(65536, true);
	std::memset(ubo.map, 0, 65536);
	std::memcpy(ubo.map, data[0].data(), std::min<size_t>(data[0].size() * 4, 65536));
	Buf gds  = MakeBuf(65536, false);
	Buf gdsh = MakeBuf(65536, true);
	std::memset(gdsh.map, 0, 65536);
	static_cast<uint32_t*>(gdsh.map)[0] = tiles;
	const int written[2] = {10, 11};
	Buf       table      = MakeBuf(16 * NB, true, true);
	Buf       bitmap[NB] {};
	std::memset(table.map, 0, 16 * NB);
	for (int i: written) {
		const uint32_t z = 256u * i, w = z + uint32_t(data[i].size() * 4);
		bitmap[i]        = MakeBuf(((w >> 7) + 1) * 4, true, true);
		uint32_t* e      = static_cast<uint32_t*>(table.map) + 4 * i;
		e[0] = uint32_t(bitmap[i].addr), e[1] = uint32_t(bitmap[i].addr >> 32), e[2] = z, e[3] = w;
	}
	pc[10] = uint32_t(table.addr), pc[11] = uint32_t(table.addr >> 32);

	// images: scene depth (sampled), colour rgba16f, depth r32f, id r32ui
	Img depth = MakeImg(VK_FORMAT_R32_SFLOAT, 4, VK_IMAGE_USAGE_SAMPLED_BIT);
	Img outs[3] = {MakeImg(VK_FORMAT_R16G16B16A16_SFLOAT, 8, VK_IMAGE_USAGE_STORAGE_BIT),
	               MakeImg(VK_FORMAT_R32_SFLOAT, 4, VK_IMAGE_USAGE_STORAGE_BIT),
	               MakeImg(VK_FORMAT_R32_UINT, 4, VK_IMAGE_USAGE_STORAGE_BIT)};
	Buf dh = MakeBuf(size_t(W) * H * 4, true);
	{
		std::mt19937 rng(91);
		auto*        p = static_cast<float*>(dh.map);
		for (size_t i = 0; i < size_t(W) * H; i++) p[i] = zero ? 0.0f : std::uniform_real_distribution<float>(0.0f, 1.0f)(rng);
	}
	Buf ib[3];
	for (int i = 0; i < 3; i++) ib[i] = MakeBuf(size_t(W) * H * outs[i].bpp, true);
	{
		Begin();
		VkImageMemoryBarrier ib4[4] {};
		Img*                 all[4] = {&depth, &outs[0], &outs[1], &outs[2]};
		for (int i = 0; i < 4; i++) {
			ib4[i]                  = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
			ib4[i].dstAccessMask    = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
			ib4[i].oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
			ib4[i].newLayout        = VK_IMAGE_LAYOUT_GENERAL;
			ib4[i].image            = all[i]->img;
			ib4[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		}
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 4, ib4);
		VkBufferImageCopy c {};
		c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		c.imageExtent      = {W, H, 1};
		vkCmdCopyBufferToImage(cmd, dh.buf, depth.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
		Submit();
	}

	VkDescriptorSetLayoutBinding lb[6] {};
	lb[0] = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NB, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[1] = {56, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[2] = {3, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[3] = {31, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[4] = {36, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[5] = {50, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	VkDescriptorSetLayoutCreateInfo dl {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	dl.bindingCount = 6;
	dl.pBindings    = lb;
	VkDescriptorSetLayout dsl;
	CHECK(vkCreateDescriptorSetLayout(dev, &dl, nullptr, &dsl));
	VkPushConstantRange        pcr {VK_SHADER_STAGE_COMPUTE_BIT, 0, 128};
	VkPipelineLayoutCreateInfo plci {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	plci.setLayoutCount         = 1;
	plci.pSetLayouts            = &dsl;
	plci.pushConstantRangeCount = 1;
	plci.pPushConstantRanges    = &pcr;
	VkPipelineLayout pl;
	CHECK(vkCreatePipelineLayout(dev, &plci, nullptr, &pl));
	VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NB + 1}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
	                              {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3}};
	VkDescriptorPoolCreateInfo dpci {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	dpci.maxSets       = 1;
	dpci.poolSizeCount = 4;
	dpci.pPoolSizes    = ps;
	VkDescriptorPool dp;
	CHECK(vkCreateDescriptorPool(dev, &dpci, nullptr, &dp));
	VkDescriptorSetAllocateInfo dsai {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
	dsai.descriptorPool     = dp;
	dsai.descriptorSetCount = 1;
	dsai.pSetLayouts        = &dsl;
	VkDescriptorSet ds;
	CHECK(vkAllocateDescriptorSets(dev, &dsai, &ds));
	VkDescriptorBufferInfo bi[NB];
	for (int i = 0; i < NB; i++) bi[i] = {dbuf[i].buf, 0, std::max<size_t>(data[i].size() * 4, 16)};
	VkDescriptorBufferInfo ui = {ubo.buf, 0, 65536}, gi = {gds.buf, 0, 65536};
	VkDescriptorImageInfo  di = {VK_NULL_HANDLE, depth.view, VK_IMAGE_LAYOUT_GENERAL};
	VkDescriptorImageInfo  oi[3];
	for (int i = 0; i < 3; i++) oi[i] = {VK_NULL_HANDLE, outs[i].view, VK_IMAGE_LAYOUT_GENERAL};
	VkWriteDescriptorSet wr[6] {};
	for (auto& w: wr) {
		w.sType  = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w.dstSet = ds;
	}
	wr[0].dstBinding = 0;  wr[0].descriptorCount = NB; wr[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; wr[0].pBufferInfo = bi;
	wr[1].dstBinding = 56; wr[1].descriptorCount = 1;  wr[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; wr[1].pBufferInfo = &ui;
	wr[2].dstBinding = 3;  wr[2].descriptorCount = 1;  wr[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; wr[2].pImageInfo = &di;
	wr[3].dstBinding = 31; wr[3].descriptorCount = 2;  wr[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; wr[3].pImageInfo = oi;
	wr[4].dstBinding = 36; wr[4].descriptorCount = 1;  wr[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; wr[4].pImageInfo = &oi[2];
	wr[5].dstBinding = 50; wr[5].descriptorCount = 1;  wr[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; wr[5].pBufferInfo = &gi;
	vkUpdateDescriptorSets(dev, 6, wr, 0, nullptr);

	VkPipeline pipes[2];
	for (int k = 0; k < 2; k++) {
		auto                     code = ReadSpv(argv[1 + k]);
		VkShaderModuleCreateInfo smci {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
		smci.codeSize = code.size() * 4;
		smci.pCode    = code.data();
		VkShaderModule sm;
		CHECK(vkCreateShaderModule(dev, &smci, nullptr, &sm));
		VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rss {
		    VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO};
		rss.requiredSubgroupSize = 32;
		VkComputePipelineCreateInfo cci {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
		cci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		cci.stage.pNext  = &rss;
		cci.stage.flags  = VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT;
		cci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
		cci.stage.module = sm;
		cci.stage.pName  = "main";
		cci.layout       = pl;
		cci.flags        = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
		CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cci, nullptr, &pipes[k]));
		VkPipelineExecutableInfoKHR ei {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
		ei.pipeline = pipes[k];
		uint32_t cnt = 0;
		vkGetPipelineExecutableStatisticsKHR(dev, &ei, &cnt, nullptr);
		std::vector<VkPipelineExecutableStatisticKHR> st(cnt, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
		vkGetPipelineExecutableStatisticsKHR(dev, &ei, &cnt, st.data());
		std::printf("%s:", k == 0 ? "A" : "B");
		for (auto& x: st)
			if (x.format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR) std::printf(" %s=%llu", x.name, (unsigned long long)x.value.u64);
		std::printf("\n");
	}

	// fresh inputs, GDS, cleared bitmaps and output images, then one dispatch
	auto load = [&]() {
		for (int i: written) std::memset(bitmap[i].map, 0, bitmap[i].size);
		for (int i = 0; i < NB; i++) {
			VkBufferCopy c {0, 0, std::max<size_t>(data[i].size() * 4, 16)};
			vkCmdCopyBuffer(cmd, hbuf[i].buf, dbuf[i].buf, 1, &c);
		}
		VkBufferCopy g {0, 0, 65536};
		vkCmdCopyBuffer(cmd, gdsh.buf, gds.buf, 1, &g);
		VkClearColorValue       cv {};
		cv.uint32[0] = cv.uint32[1] = cv.uint32[2] = cv.uint32[3] = 0x7777u;
		VkImageSubresourceRange rg {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		for (auto& o: outs) vkCmdClearColorImage(cmd, o.img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rg);
		Barrier();
	};
	auto record = [&](int k) {
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipes[k]);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
		vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 128, pc);
		vkCmdDispatch(cmd, uint32_t(groups), 1, 1);
	};
	Buf readback[NB] {};
	for (int i: written) readback[i] = MakeBuf(std::max<size_t>(data[i].size() * 4, 16), true);
	// four results: A, A again, B, B again
	struct Out {
		std::vector<uint32_t> buf[NB], bits[NB], img[3];
		uint32_t              gds1;
	};
	std::vector<Out> res(4);
	Buf              gdsr = MakeBuf(16, true);
	for (int r = 0; r < 4; r++) {
		const int k = r / 2;
		Begin();
		load();
		record(k);
		Barrier();
		for (int i: written) {
			VkBufferCopy c {0, 0, readback[i].size};
			vkCmdCopyBuffer(cmd, dbuf[i].buf, readback[i].buf, 1, &c);
		}
		for (int i = 0; i < 3; i++) {
			VkBufferImageCopy c {};
			c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
			c.imageExtent      = {W, H, 1};
			vkCmdCopyImageToBuffer(cmd, outs[i].img, VK_IMAGE_LAYOUT_GENERAL, ib[i].buf, 1, &c);
		}
		VkBufferCopy g {0, 0, 16};
		vkCmdCopyBuffer(cmd, gds.buf, gdsr.buf, 1, &g);
		const char* rtag = (k == 0) ? (r == 0 ? "A#0" : "A#1") : (r == 2 ? "B#0" : "B#1");
		if (!Submit(timeout_ms, rtag)) return 3;
		for (int i: written) {
			res[r].buf[i].resize(readback[i].size / 4);
			std::memcpy(res[r].buf[i].data(), readback[i].map, readback[i].size);
			res[r].bits[i].resize(bitmap[i].size / 4);
			std::memcpy(res[r].bits[i].data(), bitmap[i].map, bitmap[i].size);
		}
		for (int i = 0; i < 3; i++) {
			res[r].img[i].resize(ib[i].size / 4);
			std::memcpy(res[r].img[i].data(), ib[i].map, ib[i].size);
		}
		res[r].gds1 = static_cast<uint32_t*>(gdsr.map)[1];
	}
	// coverage: pixels the hair touched in A's colour image (alpha or colour not the clear value)
	{
		uint64_t cov = 0, idn = 0;
		for (size_t p = 0; p < size_t(W) * H; p++) {
			cov += res[0].img[0][2 * p] != 0x77777777u || res[0].img[0][2 * p + 1] != 0x77777777u;
			idn += res[0].img[2][p] != 0x7777u && res[0].img[2][p] != 0;
		}
		uint64_t chg[NB] {};
		for (int i: written)
			for (size_t w = 0; w < data[i].size(); w++) chg[i] += res[0].buf[i][w] != data[i][w];
		std::printf("A wrote: %llu colour texels, %llu nonzero ids, b10 %llu dwords changed, b11 %llu, gds[1] %u\n",
		            (unsigned long long)cov, (unsigned long long)idn, (unsigned long long)chg[10], (unsigned long long)chg[11], res[0].gds1);
	}
	auto cmp = [&](int x, int y, const char* what) {
		std::printf("-- %s\n", what);
		uint64_t total = 0;
		// colour: per-channel f16 difference
		uint64_t cd = 0;
		float    maxd = 0;
		for (size_t p = 0; p < size_t(W) * H * 2; p++) {
			const uint32_t a = res[x].img[0][p], b = res[y].img[0][p];
			if (a == b) continue;
			cd++;
			for (int h = 0; h < 2; h++) {
				const float fa = Half(uint16_t(a >> (16 * h))), fb = Half(uint16_t(b >> (16 * h)));
				if (fa != fb) maxd = (std::max)(maxd, std::fabs(fa - fb));
			}
		}
		uint64_t zd = 0, idd = 0;
		for (size_t p = 0; p < size_t(W) * H; p++) {
			zd += res[x].img[1][p] != res[y].img[1][p];
			idd += res[x].img[2][p] != res[y].img[2][p];
		}
		for (size_t p = 0, shown = 0; p < size_t(W) * H && shown < 6; p++)
			if (res[x].img[1][p] != res[y].img[1][p])
				shown++, std::printf("  depth at %zu,%zu: %.9g vs %.9g (%08x vs %08x), colour %08x %08x vs %08x %08x\n", p % W, p / W,
				                     F(res[x].img[1][p]), F(res[y].img[1][p]), res[x].img[1][p], res[y].img[1][p], res[x].img[0][2 * p], res[x].img[0][2 * p + 1],
				                     res[y].img[0][2 * p], res[y].img[0][2 * p + 1]);
		std::printf("colour %llu dwords differ (max %g), depth %llu texels, id %llu texels\n", (unsigned long long)cd, maxd,
		            (unsigned long long)zd, (unsigned long long)idd);
		total += cd + zd + idd;
		for (int i: written) {
			uint64_t d = 0;
			for (size_t w = 0; w < res[x].buf[i].size(); w++) d += res[x].buf[i][w] != res[y].buf[i][w];
			const bool bs = res[x].bits[i] == res[y].bits[i];
			std::printf("b%d: %llu dwords differ, dirty bitmap %s", i, (unsigned long long)d, bs ? "same" : "DIFFERS");
			total += d + (bs ? 0 : 1);
			if (i == 10 && groups == 1) {
				// per 32768-dword region (colour, id): same values in any order?
				const uint32_t base = off[10] / 4;
				for (int reg = 0; reg < 2; reg++) {
					std::vector<uint32_t> va(res[x].buf[10].begin() + base + reg * 32768, res[x].buf[10].begin() + base + (reg + 1) * 32768);
					std::vector<uint32_t> vb(res[y].buf[10].begin() + base + reg * 32768, res[y].buf[10].begin() + base + (reg + 1) * 32768);
					std::sort(va.begin(), va.end());
					std::sort(vb.begin(), vb.end());
					std::printf(", region %d as a set %s", reg, va == vb ? "same" : "DIFFERS");
				}
			}
			std::printf("\n");
		}
		std::printf("gds[1] %u vs %u\n", res[x].gds1, res[y].gds1);
		return total;
	};
	uint64_t b11_defects = 0;
	const char* rlabels[4] = {"A#0", "A#1", "B#0", "B#1"};
	for (int r = 0; r < 4; r++) {
		b11_defects += CheckB11Cycles(res[r].buf[11].data(), res[r].buf[11].size(),
		                              res[r].bits[11].data(), res[r].bits[11].size(),
		                              cb, pc, groups, rlabels[r]);
	}
	cmp(0, 1, "A vs A (noise of the original)");
	cmp(2, 3, "B vs B (noise of the rewrite)");
	const uint64_t bad = cmp(0, 2, "A vs B");

	VkQueryPoolCreateInfo qpci {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
	qpci.queryType  = VK_QUERY_TYPE_TIMESTAMP;
	qpci.queryCount = 4;
	VkQueryPool qp;
	CHECK(vkCreateQueryPool(dev, &qpci, nullptr, &qp));
	std::vector<double> ms[2];
	for (int r = 0; r < runs; r++) {
		Begin();
		vkCmdResetQueryPool(cmd, qp, 0, 4);
		for (int k = 0; k < 2; k++) {
			load();
			vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 2 * k);
			record(k);
			vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 2 * k + 1);
			Barrier();
		}
		if (!Submit(timeout_ms * 2ULL, "timing-pair")) return 3;
		uint64_t ts[4];
		CHECK(vkGetQueryPoolResults(dev, qp, 0, 4, sizeof(ts), ts, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
		for (int k = 0; k < 2; k++) ms[k].push_back((ts[2 * k + 1] - ts[2 * k]) * props.limits.timestampPeriod * 1e-6);
	}
	for (int k = 0; k < 2; k++) {
		std::sort(ms[k].begin(), ms[k].end());
		std::printf("%s: median %.3f ms  min %.3f ms  (%d runs)\n", k == 0 ? "A" : "B", ms[k][ms[k].size() / 2], ms[k][0], runs);
	}

	// ---- Persistent-group hang/race stress phase ----
	// Replicates valid b2 tiles by tile_mult so each of the `groups` (default 144) persistent workgroups
	// processes many tiles per dispatch, with per-dispatch fence timeout and buffer 11 cycle detection.
	if (stress_iters > 0 && tiles > 0) {
		const uint32_t stress_tiles = tiles * tile_mult;
		const size_t   b2_prefix    = off[2];
		const size_t   b2_tile_bytes = size_t(tiles) * 8;
		const size_t   b2_stress_bytes = std::max<size_t>(b2_prefix + size_t(stress_tiles) * 8, 16);
		Buf            dbuf_b2s     = MakeBuf(b2_stress_bytes, false);
		Buf            hbuf_b2s     = MakeBuf(b2_stress_bytes, true);
		std::memset(hbuf_b2s.map, 0, b2_stress_bytes);
		const uint8_t* src_tiles = reinterpret_cast<const uint8_t*>(data[2].data()) + b2_prefix;
		for (uint32_t m = 0; m < tile_mult; m++) {
			std::memcpy(static_cast<uint8_t*>(hbuf_b2s.map) + b2_prefix + size_t(m) * b2_tile_bytes,
			            src_tiles, b2_tile_bytes);
		}
		Buf gdsh_s = MakeBuf(65536, true);
		std::memset(gdsh_s.map, 0, 65536);
		static_cast<uint32_t*>(gdsh_s.map)[0] = stress_tiles;

		// Rebind buffers[2] to the expanded tile list for stress dispatches.
		bi[2] = {dbuf_b2s.buf, 0, b2_stress_bytes};
		VkWriteDescriptorSet wr2 {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
		wr2.dstSet          = ds;
		wr2.dstBinding      = 0;
		wr2.dstArrayElement = 2;
		wr2.descriptorCount = 1;
		wr2.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		wr2.pBufferInfo     = &bi[2];
		vkUpdateDescriptorSets(dev, 1, &wr2, 0, nullptr);

		std::printf("-- stress: %u iters, %d groups, %u tiles (%ux%u, ~%.1f tiles/group), timeout %u ms\n",
		            stress_iters, groups, stress_tiles, tiles, tile_mult, double(stress_tiles) / double(groups), timeout_ms);
		std::fflush(stdout);

		const int k_start = stress_both ? 0 : 1;
		for (int k = k_start; k < 2; k++) {
			const char* sname = (k == 0) ? "A" : "B";
			for (uint32_t it = 0; it < stress_iters; it++) {
				Begin();
				for (int i: written) std::memset(bitmap[i].map, 0, bitmap[i].size);
				for (int i = 0; i < NB; i++) {
					if (i == 2) {
						VkBufferCopy c {0, 0, b2_stress_bytes};
						vkCmdCopyBuffer(cmd, hbuf_b2s.buf, dbuf_b2s.buf, 1, &c);
					} else {
						VkBufferCopy c {0, 0, std::max<size_t>(data[i].size() * 4, 16)};
						vkCmdCopyBuffer(cmd, hbuf[i].buf, dbuf[i].buf, 1, &c);
					}
				}
				VkBufferCopy g {0, 0, 65536};
				vkCmdCopyBuffer(cmd, gdsh_s.buf, gds.buf, 1, &g);
				Barrier();
				record(k);
				Barrier();
				VkBufferCopy cb11 {0, 0, readback[11].size};
				vkCmdCopyBuffer(cmd, dbuf[11].buf, readback[11].buf, 1, &cb11);
				VkBufferCopy cg {0, 0, 16};
				vkCmdCopyBuffer(cmd, gds.buf, gdsr.buf, 1, &cg);

				char tag[64];
				std::snprintf(tag, sizeof(tag), "stress %s iter %u/%u", sname, it + 1, stress_iters);
				if (!Submit(timeout_ms, tag)) {
					std::printf("FAIL: %s hung (groups=%d, tiles=%u)\n", tag, groups, stress_tiles);
					return 3;
				}
				const uint64_t cyc = CheckB11Cycles(static_cast<const uint32_t*>(readback[11].map),
				                                    readback[11].size / 4,
				                                    static_cast<const uint32_t*>(bitmap[11].map),
				                                    bitmap[11].size / 4,
				                                    cb, pc, groups, tag, true);
				if (cyc != 0) {
					std::printf("FAIL: %s detected %llu buffer-11 link defects\n", tag, (unsigned long long)cyc);
					return 4;
				}
				if ((it + 1) % 25 == 0 || it + 1 == stress_iters) {
					std::printf("  stress %s: %u/%u ok (gds[1]=%u)\n", sname, it + 1, stress_iters,
					            static_cast<uint32_t*>(gdsr.map)[1]);
					std::fflush(stdout);
				}
			}
		}
	}

	if (b11_defects != 0) return 4;
	return bad != 0 ? 2 : 0;
}