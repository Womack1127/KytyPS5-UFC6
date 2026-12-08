#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#define FN(x) static PFN_##x x;
#define VKFNS                                                                                                   \
	FN(vkCreateDevice) FN(vkEnumeratePhysicalDevices) FN(vkGetPhysicalDeviceProperties)                         \
	FN(vkGetPhysicalDeviceMemoryProperties) FN(vkGetPhysicalDeviceQueueFamilyProperties) FN(vkGetDeviceQueue)   \
	FN(vkCreateBuffer) FN(vkGetBufferMemoryRequirements) FN(vkAllocateMemory) FN(vkBindBufferMemory)            \
	FN(vkMapMemory) FN(vkCreateDescriptorSetLayout) FN(vkCreatePipelineLayout)                                  \
	FN(vkCreateShaderModule) FN(vkCreateComputePipelines) FN(vkCreateDescriptorPool)                            \
	FN(vkAllocateDescriptorSets) FN(vkUpdateDescriptorSets) FN(vkCreateCommandPool)                             \
	FN(vkAllocateCommandBuffers) FN(vkBeginCommandBuffer) FN(vkEndCommandBuffer) FN(vkQueueSubmit)              \
	FN(vkQueueWaitIdle) FN(vkCmdBindPipeline) FN(vkCmdBindDescriptorSets)                                       \
	FN(vkCmdDispatch) FN(vkCmdPipelineBarrier) FN(vkCmdFillBuffer) FN(vkCmdCopyBuffer)                          \
	FN(vkCreateQueryPool) FN(vkCmdResetQueryPool) FN(vkCmdWriteTimestamp)                                       \
	FN(vkGetQueryPoolResults) FN(vkResetCommandBuffer) FN(vkGetPhysicalDeviceFeatures2)                         \
	FN(vkGetPipelineExecutablePropertiesKHR) FN(vkGetPipelineExecutableStatisticsKHR)                           \
	FN(vkGetBufferDeviceAddress)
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
	for (uint32_t i = 0; i < memprops.memoryTypeCount; i++)
		if ((bits & (1u << i)) && (memprops.memoryTypes[i].propertyFlags & want) == want) return i;
	std::fprintf(stderr, "no memory type (bits=0x%x want=0x%x)\n", bits, want);
	std::exit(1);
}

struct Buf {
	VkBuffer buf;
	void*    map;
	size_t   size;
	uint64_t addr;
};

static Buf MakeBuf(size_t size, bool host, bool bda = false) {
	Buf                b {};
	VkBufferCreateInfo ci {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	ci.size  = size;
	ci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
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

// ---- BDA page table constants matching spv_ba78160c39d50f77_pro.spvasm (%238..%282) & bufferCache.h ----
static constexpr uint64_t kBdaPageBits     = 14;
static constexpr uint64_t kBdaPageSize     = 1ull << kBdaPageBits; // 16 KiB
static constexpr uint64_t kBdaNumPages     = 100663296ull;         // CACHING_NUMPAGES
static constexpr uint64_t kBdaHiBase       = 8796093022208ull;     // 0x800_0000_0000
static constexpr uint64_t kBdaHiSub        = 7696581394432ull;     // 0x700_0000_0000
static constexpr uint64_t kBdaLoLimit      = 1099511627776ull;     // 0x100_0000_0000
static constexpr uint64_t kBdaTableBytes   = (kBdaNumPages + 1ull) * sizeof(uint64_t);
static constexpr uint64_t kFaultWords      = (kBdaNumPages + 31ull) / 32ull;
static constexpr uint64_t kFaultBytes      = kFaultWords * sizeof(uint32_t);

static uint64_t GuestPageIndex(uint64_t guest_addr) {
	const bool     is_hi = guest_addr >= kBdaHiBase;
	const uint64_t adj   = is_hi ? (guest_addr - kBdaHiSub) : guest_addr;
	return adj >> kBdaPageBits;
}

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

struct BdaRegions {
	uint64_t hdr_va = 0;
	uint64_t root_aabb_lo = 0, root_aabb_hi = 0;
	uint64_t node_lo = 0, node_hi = 0;
	uint64_t cnt_lo = 0, cnt_hi = 0;
};

static const char* RegionName(const BdaRegions& reg, uint64_t va) {
	if (va >= reg.root_aabb_lo && va < reg.root_aabb_hi) return "root_aabb";
	if (va >= reg.node_lo && va < reg.node_hi) return "nodes";
	if (va >= reg.cnt_lo && va < reg.cnt_hi) return "counters";
	return "other";
}

// ---- bdabench: standalone Vulkan harness for BDA-only compute shaders (ba78160c39d50f77) ----
//   bdabench <a.spv> <b.spv> <dump dir> <dispatch n> [runs] [shader_hash_hex]
// Loads <dump dir>\<hash>_<n>_{meta,in,out}.bin produced by KYTY_DEBUG_BDA_CAPTURE.
int main(int argc, char** argv) {
	if (argc < 5) {
		std::fprintf(stderr, "usage: bdabench <a.spv> <b.spv> <dump dir> <dispatch n> [runs] [hash_hex]\n");
		return 1;
	}
	const std::string dump_dir = argv[3];
	const uint64_t    disp_n   = std::strtoull(argv[4], nullptr, 10);
	const int         runs     = argc > 5 ? std::atoi(argv[5]) : 11;
	const std::string hash_str = argc > 6 ? argv[6] : "ba78160c39d50f77";

	const std::string prefix = dump_dir + "\\" + hash_str + "_" + std::to_string(disp_n);
	BdaDumpHeader         hdr {};
	std::vector<uint32_t> shader_data;
	std::vector<uint64_t> page_vaddrs;
	{
		std::ifstream f(prefix + "_meta.bin", std::ios::binary);
		if (!f) {
			std::fprintf(stderr, "cannot open %s_meta.bin\n", prefix.c_str());
			return 1;
		}
		f.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
		if (!f || hdr.magic != 0x42444131u || hdr.version != 1u || hdr.page_size != kBdaPageSize) {
			std::fprintf(stderr, "bad meta header in %s_meta.bin (magic=0x%08x ver=%u page=%u)\n",
			             prefix.c_str(), hdr.magic, hdr.version, hdr.page_size);
			return 1;
		}
		shader_data.resize(hdr.shader_data_count);
		page_vaddrs.resize(hdr.page_count);
		if (hdr.shader_data_count) f.read(reinterpret_cast<char*>(shader_data.data()), hdr.shader_data_count * 4ull);
		if (hdr.page_count) f.read(reinterpret_cast<char*>(page_vaddrs.data()), hdr.page_count * 8ull);
		if (!f) {
			std::fprintf(stderr, "truncated %s_meta.bin\n", prefix.c_str());
			return 1;
		}
	}

	const size_t total_page_bytes  = size_t(hdr.page_count) * size_t(kBdaPageSize);
	const size_t total_page_dwords = total_page_bytes / 4;
	std::vector<uint32_t> in_dwords(total_page_dwords, 0);
	{
		std::ifstream f(prefix + "_in.bin", std::ios::binary);
		if (!f) {
			std::fprintf(stderr, "cannot open %s_in.bin\n", prefix.c_str());
			return 1;
		}
		f.read(reinterpret_cast<char*>(in_dwords.data()), total_page_bytes);
		if (!f) {
			std::fprintf(stderr, "truncated %s_in.bin\n", prefix.c_str());
			return 1;
		}
	}

	bool                  has_ref_out = false;
	std::vector<uint32_t> ref_dwords;
	{
		std::ifstream f(prefix + "_out.bin", std::ios::binary);
		if (f) {
			ref_dwords.resize(total_page_dwords, 0);
			f.read(reinterpret_cast<char*>(ref_dwords.data()), total_page_bytes);
			has_ref_out = bool(f);
		}
	}

	std::printf("dispatch #%llu (%016llx): td=%u args=%ux%ux%u groups=%ux%ux%u local=%ux%ux%u sdata=%u pages=%u (%.2f MiB)\n",
	            (unsigned long long)hdr.dispatch_index, (unsigned long long)hdr.shader_hash, hdr.thread_dimensions,
	            hdr.indirect_args[0], hdr.indirect_args[1], hdr.indirect_args[2],
	            hdr.dispatch_groups[0], hdr.dispatch_groups[1], hdr.dispatch_groups[2],
	            hdr.local_size[0], hdr.local_size[1], hdr.local_size[2],
	            hdr.shader_data_count, hdr.page_count, double(total_page_bytes) / (1024.0 * 1024.0));

	// Identify ba78160c sub-regions from shader_data[0..1] + captured AS header for diagnostics.
	BdaRegions regions {};
	if (shader_data.size() >= 2) {
		const uint64_t hva  = uint64_t(shader_data[0]) | (uint64_t(shader_data[1] & 0xffffu) << 32u);
		const uint64_t hpg  = hva & ~(kBdaPageSize - 1ull);
		const auto     it   = std::lower_bound(page_vaddrs.begin(), page_vaddrs.end(), hpg);
		if (it != page_vaddrs.end() && *it == hpg) {
			const size_t p_idx = size_t(it - page_vaddrs.begin());
			const size_t dw0   = p_idx * (kBdaPageSize / 4) + size_t((hva - hpg) / 4);
			if (dw0 + 33 <= in_dwords.size()) {
				const uint32_t* h = &in_dwords[dw0];
				regions.hdr_va       = hva;
				regions.root_aabb_lo = hva + 152ull;
				regions.root_aabb_hi = hva + 176ull;
				regions.node_lo      = hva + (uint64_t(h[8]) | (uint64_t(h[9]) << 32u));
				regions.node_hi      = regions.node_lo + uint64_t(h[22]) * 64ull;
				regions.cnt_lo       = hva + (uint64_t(h[14]) | (uint64_t(h[15]) << 32u));
				regions.cnt_hi       = regions.cnt_lo + uint64_t(h[29]) * 4ull;
			}
		}
	}

	// ---- Vulkan 1.3 initialization (matching hairbench.cpp) ----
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
	VkPhysicalDeviceFeatures2 f2 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
	f2.features.robustBufferAccess = VK_TRUE;
	f2.features.shaderInt64        = VK_TRUE;
	f2.pNext                       = &f12;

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

	// ---- Allocate BDA page memory, zero page, page table (b51), fault buffer (b52), shader_data (b54) ----
	const size_t pages_alloc = std::max<size_t>(total_page_bytes, kBdaPageSize);
	Buf pages_dev = MakeBuf(pages_alloc, false, true);
	Buf pages_in  = MakeBuf(pages_alloc, true, false);
	Buf pages_rb  = MakeBuf(pages_alloc, true, false);
	if (total_page_bytes > 0) std::memcpy(pages_in.map, in_dwords.data(), total_page_bytes);

	Buf zero_page = MakeBuf(kBdaPageSize, false, true);
	Buf pagetable = MakeBuf(size_t(kBdaTableBytes), false, false);
	Buf fault_dev = MakeBuf(size_t(kFaultBytes), false, false);
	Buf fault_rb  = MakeBuf(size_t(kFaultBytes), true, false);

	const size_t sdata_bytes = std::max<size_t>(shader_data.size() * 4, 32);
	Buf          sdata_buf   = MakeBuf(sdata_bytes, true, false);
	std::memset(sdata_buf.map, 0, sdata_bytes);
	if (!shader_data.empty()) std::memcpy(sdata_buf.map, shader_data.data(), shader_data.size() * 4);

	// Stage the (page_count + 1) non-zero page-table entries and upload them into the zeroed table.
	const size_t pt_entries = size_t(hdr.page_count) + 1;
	Buf          pt_stage   = MakeBuf(pt_entries * sizeof(uint64_t), true, false);
	auto*        pt_vals    = static_cast<uint64_t*>(pt_stage.map);
	std::vector<VkBufferCopy> pt_copies;
	pt_copies.reserve(pt_entries);
	for (size_t i = 0; i < hdr.page_count; i++) {
		const uint64_t idx = GuestPageIndex(page_vaddrs[i]);
		if (idx >= kBdaNumPages) {
			std::fprintf(stderr, "page[%zu] VA 0x%016llx out of page-table range (idx=%llu)\n",
			             i, (unsigned long long)page_vaddrs[i], (unsigned long long)idx);
			return 1;
		}
		pt_vals[i] = pages_dev.addr + uint64_t(i) * kBdaPageSize;
		pt_copies.push_back({i * sizeof(uint64_t), idx * sizeof(uint64_t), sizeof(uint64_t)});
	}
	pt_vals[hdr.page_count] = zero_page.addr;
	pt_copies.push_back({size_t(hdr.page_count) * sizeof(uint64_t), kBdaNumPages * sizeof(uint64_t), sizeof(uint64_t)});

	{
		Begin();
		vkCmdFillBuffer(cmd, zero_page.buf, 0, kBdaPageSize, 0);
		vkCmdFillBuffer(cmd, pagetable.buf, 0, kBdaTableBytes, 0);
		Barrier();
		vkCmdCopyBuffer(cmd, pt_stage.buf, pagetable.buf, uint32_t(pt_copies.size()), pt_copies.data());
		Barrier();
		Submit();
	}

	// ---- Descriptor set 0: bindings 51 (bda_pagetable), 52 (fault_buffer), 54 (shader_data); no push constants ----
	VkDescriptorSetLayoutBinding lb[3] {};
	lb[0] = {51, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[1] = {52, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[2] = {54, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	VkDescriptorSetLayoutCreateInfo dl {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	dl.bindingCount = 3;
	dl.pBindings    = lb;
	VkDescriptorSetLayout dsl;
	CHECK(vkCreateDescriptorSetLayout(dev, &dl, nullptr, &dsl));

	VkPipelineLayoutCreateInfo plci {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	plci.setLayoutCount = 1;
	plci.pSetLayouts    = &dsl;
	VkPipelineLayout pl;
	CHECK(vkCreatePipelineLayout(dev, &plci, nullptr, &pl));

	VkDescriptorPoolSize       ps[1] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3}};
	VkDescriptorPoolCreateInfo dpci {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	dpci.maxSets       = 1;
	dpci.poolSizeCount = 1;
	dpci.pPoolSizes    = ps;
	VkDescriptorPool dp;
	CHECK(vkCreateDescriptorPool(dev, &dpci, nullptr, &dp));

	VkDescriptorSetAllocateInfo dsai {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
	dsai.descriptorPool     = dp;
	dsai.descriptorSetCount = 1;
	dsai.pSetLayouts        = &dsl;
	VkDescriptorSet ds;
	CHECK(vkAllocateDescriptorSets(dev, &dsai, &ds));

	VkDescriptorBufferInfo bi_pt {pagetable.buf, 0, kBdaTableBytes};
	VkDescriptorBufferInfo bi_fb {fault_dev.buf, 0, kFaultBytes};
	VkDescriptorBufferInfo bi_sd {sdata_buf.buf, 0, sdata_bytes};
	VkWriteDescriptorSet   wr[3] {};
	for (auto& w: wr) {
		w.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w.dstSet          = ds;
		w.descriptorCount = 1;
		w.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	}
	wr[0].dstBinding = 51; wr[0].pBufferInfo = &bi_pt;
	wr[1].dstBinding = 52; wr[1].pBufferInfo = &bi_fb;
	wr[2].dstBinding = 54; wr[2].pBufferInfo = &bi_sd;
	vkUpdateDescriptorSets(dev, 3, wr, 0, nullptr);

	// ---- Create pipelines A & B and print executable statistics (register counts, etc.) ----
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
		ei.pipeline  = pipes[k];
		uint32_t cnt = 0;
		vkGetPipelineExecutableStatisticsKHR(dev, &ei, &cnt, nullptr);
		std::vector<VkPipelineExecutableStatisticKHR> st(cnt, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
		vkGetPipelineExecutableStatisticsKHR(dev, &ei, &cnt, st.data());
		std::printf("%s:", k == 0 ? "A" : "B");
		for (auto& x: st)
			if (x.format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR)
				std::printf(" %s=%llu", x.name, (unsigned long long)x.value.u64);
		std::printf("\n");
	}

	auto load = [&]() {
		vkCmdFillBuffer(cmd, fault_dev.buf, 0, kFaultBytes, 0);
		if (total_page_bytes > 0) {
			VkBufferCopy c {0, 0, total_page_bytes};
			vkCmdCopyBuffer(cmd, pages_in.buf, pages_dev.buf, 1, &c);
		}
		Barrier();
	};
	auto record = [&](int k) {
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipes[k]);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
		vkCmdDispatch(cmd, hdr.dispatch_groups[0], hdr.dispatch_groups[1], hdr.dispatch_groups[2]);
	};

	// ---- Four verification runs: A0, A1, B0, B1 ----
	struct RunOut {
		std::vector<uint32_t> pages;
		std::vector<uint32_t> faults;
		uint64_t              fault_bits = 0;
	};
	std::vector<RunOut> res(4);
	for (int r = 0; r < 4; r++) {
		const int k = r / 2;
		Begin();
		load();
		record(k);
		Barrier();
		if (total_page_bytes > 0) {
			VkBufferCopy c {0, 0, total_page_bytes};
			vkCmdCopyBuffer(cmd, pages_dev.buf, pages_rb.buf, 1, &c);
		}
		VkBufferCopy fc {0, 0, kFaultBytes};
		vkCmdCopyBuffer(cmd, fault_dev.buf, fault_rb.buf, 1, &fc);
		Submit();

		res[r].pages.resize(total_page_dwords);
		if (total_page_bytes > 0) std::memcpy(res[r].pages.data(), pages_rb.map, total_page_bytes);
		res[r].faults.resize(size_t(kFaultWords));
		std::memcpy(res[r].faults.data(), fault_rb.map, size_t(kFaultBytes));
		for (uint32_t w: res[r].faults) {
			if (w) res[r].fault_bits += std::popcount(w);
		}
	}

	// Coverage summary: how much A changed from _in.bin
	{
		uint64_t chg_dw = 0, chg_pg = 0;
		for (size_t p = 0; p < hdr.page_count; p++) {
			bool pg_dirty = false;
			for (size_t j = 0; j < kBdaPageSize / 4; j++) {
				const size_t w = p * (kBdaPageSize / 4) + j;
				if (res[0].pages[w] != in_dwords[w]) {
					chg_dw++;
					pg_dirty = true;
				}
			}
			if (pg_dirty) chg_pg++;
		}
		std::printf("A wrote: %llu dwords across %llu / %u pages, fault_bits=%llu (B fault_bits=%llu)\n",
		            (unsigned long long)chg_dw, (unsigned long long)chg_pg, hdr.page_count,
		            (unsigned long long)res[0].fault_bits, (unsigned long long)res[2].fault_bits);
	}

	auto cmp_vecs = [&](const std::vector<uint32_t>& va, const std::vector<uint32_t>& vb,
	                    const std::vector<uint32_t>* fa, const std::vector<uint32_t>* fb,
	                    const char* what) -> uint64_t {
		std::printf("-- %s\n", what);
		uint64_t diff_dw = 0, diff_pg = 0;
		uint64_t diff_root = 0, diff_nodes = 0, diff_cnt = 0, diff_other = 0;
		double   max_abs = 0.0, max_rel = 0.0;
		uint64_t shown = 0;
		for (size_t p = 0; p < hdr.page_count; p++) {
			bool pg_diff = false;
			for (size_t j = 0; j < kBdaPageSize / 4; j++) {
				const size_t   w  = p * (kBdaPageSize / 4) + j;
				const uint32_t a  = va[w], b = vb[w];
				if (a == b) continue;
				diff_dw++;
				pg_diff = true;
				const uint64_t gva = page_vaddrs[p] + j * 4ull;
				const char*    rn  = RegionName(regions, gva);
				if (std::strcmp(rn, "root_aabb") == 0) diff_root++;
				else if (std::strcmp(rn, "nodes") == 0) diff_nodes++;
				else if (std::strcmp(rn, "counters") == 0) diff_cnt++;
				else diff_other++;

				const float fa_v = F(a), fb_v = F(b);
				if (std::isfinite(fa_v) && std::isfinite(fb_v)) {
					const double ad = std::fabs(double(fa_v) - double(fb_v));
					const double rd = ad / std::max<double>(std::max<double>(std::fabs(fa_v), std::fabs(fb_v)), 1e-30);
					if (ad > max_abs) max_abs = ad;
					if (rd > max_rel) max_rel = rd;
				}
				if (shown++ < 10) {
					std::printf("  [%s] va=0x%016llx (page %zu +0x%zx): 0x%08x vs 0x%08x (f32 %.9g vs %.9g)\n",
					            rn, (unsigned long long)gva, p, j * 4, a, b, fa_v, fb_v);
				}
			}
			if (pg_diff) diff_pg++;
		}
		uint64_t fault_diff = 0;
		if (fa && fb) {
			for (size_t i = 0; i < fa->size(); i++) {
				if ((*fa)[i] != (*fb)[i]) fault_diff++;
			}
		}
		std::printf("pages: %llu dwords differ across %llu pages (root_aabb=%llu nodes=%llu counters=%llu other=%llu), "
		            "max_abs=%.6g max_rel=%.6g; fault_buffer: %llu words differ\n",
		            (unsigned long long)diff_dw, (unsigned long long)diff_pg,
		            (unsigned long long)diff_root, (unsigned long long)diff_nodes,
		            (unsigned long long)diff_cnt, (unsigned long long)diff_other,
		            max_abs, max_rel, (unsigned long long)fault_diff);
		return diff_dw + fault_diff;
	};

	cmp_vecs(res[0].pages, res[1].pages, &res[0].faults, &res[1].faults, "A vs A (determinism of original)");
	cmp_vecs(res[2].pages, res[3].pages, &res[2].faults, &res[3].faults, "B vs B (determinism of replacement)");
	const uint64_t bad = cmp_vecs(res[0].pages, res[2].pages, &res[0].faults, &res[2].faults, "A vs B");
	if (has_ref_out) {
		cmp_vecs(res[0].pages, ref_dwords, nullptr, nullptr, "A vs live-capture _out.bin (reference)");
	}

	// ---- Timing over `runs` iterations (fresh memory restore before each dispatch) ----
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
		Submit();
		uint64_t ts[4];
		CHECK(vkGetQueryPoolResults(dev, qp, 0, 4, sizeof(ts), ts, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
		for (int k = 0; k < 2; k++)
			ms[k].push_back((ts[2 * k + 1] - ts[2 * k]) * props.limits.timestampPeriod * 1e-6);
	}
	for (int k = 0; k < 2; k++) {
		std::sort(ms[k].begin(), ms[k].end());
		std::printf("%s: median %.3f ms  min %.3f ms  (%d runs)\n",
		            k == 0 ? "A" : "B", ms[k][ms[k].size() / 2], ms[k][0], runs);
	}
	if (ms[1][ms[1].size() / 2] > 0.0) {
		std::printf("speedup: %.2fx\n", ms[0][ms[0].size() / 2] / ms[1][ms[1].size() / 2]);
	}
	return bad != 0 ? 2 : 0;
}