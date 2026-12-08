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

static VkDevice         dev;
static VkPhysicalDevice phys;
static VkQueue          queue;
static VkCommandBuffer  cmd;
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
static uint32_t U(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

// ---- clothbench: UFC 6 cloth solver 11699e14 (one 1024-lane workgroup), translation vs replacement ----
//   clothbench <a.spv> <b.spv> <dump dir> <dispatch n> <log with push-words> [runs]
// Inputs: <dump dir>\11699e14b6c65766_<n>_b<i>.bin (KYTY_DEBUG_DISPATCH_INPUTS_SAVE) and the line
// "push-words: cs 11699e14b6c65766 #<n>: <32 words>" (KYTY_DEBUG_PUSH_DUMP) of the same run. Buffer 1
// (25 MiB, never dumped) is filled with small random floats, the same for both shaders. Each buffer
// sits at its push byte offset in its binding. Written buffers 4, 5, 7 and their dirty-track bitmaps
// (table through push words 21-22, entry k at byte offset 256 * k) must match bit for bit.
static constexpr int      NB   = 23;
static constexpr uint32_t B1SZ = 0x186a000;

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
	const std::string key = "push-words: cs 11699e14b6c65766 #" + std::to_string(n) + ":";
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

int main(int argc, char** argv) {
	if (argc < 6) {
		std::fprintf(stderr, "clothbench a.spv b.spv dumpdir n pushlog [runs]\n");
		return 1;
	}
	const int disp = std::atoi(argv[4]);
	const int runs = argc > 6 ? std::atoi(argv[6]) : 21;
	uint32_t  pc[32];
	if (!ReadPush(argv[5], disp, pc)) {
		std::fprintf(stderr, "no push-words line for #%d in %s\n", disp, argv[5]);
		return 1;
	}
	// guest data per binding, at the binding's byte offset
	std::vector<uint32_t> data[NB];
	uint32_t              off[NB];
	for (int i = 0; i < NB; i++) {
		off[i] = (pc[i / 4] >> (8 * (i % 4))) & 255u;
		std::vector<uint32_t> d;
		// b1 (25 MiB) is dumped only at #0, #1 and every 2000th (KYTY_DEBUG_DISPATCH_INPUTS_BIG_MIB):
		// the real one when it is there, random floats otherwise.
		char b1name[64];
		std::snprintf(b1name, sizeof(b1name), "\\11699e14b6c65766_%d_b1.bin", disp);
		if (i == 1) d = ReadDump(std::string(argv[3]) + b1name);
		if (i == 1) std::printf("b1: %s\n", d.empty() ? "random" : "dump");
		if (i == 1 && d.empty()) {
			std::mt19937 rng(77);
			d.resize(B1SZ / 4);
			for (auto& w: d) w = U(std::uniform_real_distribution<float>(-0.05f, 0.05f)(rng));
		} else {
			char name[64];
			std::snprintf(name, sizeof(name), "\\11699e14b6c65766_%d_b%d.bin", disp, i);
			d = ReadDump(std::string(argv[3]) + name);
			if (d.empty()) {
				std::fprintf(stderr, "missing dump b%d\n", i);
				return 1;
			}
		}
		// The binding starts off[i] bytes into the buffer (formatted buffers can start mid-dword).
		data[i].assign((off[i] + d.size() * 4 + 3) / 4, 0);
		std::memcpy(reinterpret_cast<uint8_t*>(data[i].data()) + off[i], d.data(), d.size() * 4);
	}
	std::printf("dispatch #%d, push:", disp);
	for (int i = 0; i < 32; i++) std::printf(" %08x", pc[i]);
	std::printf("\n");
	HMODULE   lib    = LoadLibraryA("vulkan-1.dll");
	gipa             = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");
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
	VkPhysicalDeviceFeatures2 f2 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
	f2.features.robustBufferAccess = VK_TRUE;
	f2.features.shaderInt64        = VK_TRUE;
	f2.pNext                       = &f12;
	float                   prio   = 1.0f;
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

	Buf dbuf[NB], hbuf[NB];
	for (int i = 0; i < NB; i++) {
		const size_t bytes = std::max<size_t>(data[i].size() * 4, 16);
		dbuf[i]            = MakeBuf(bytes, false);
		hbuf[i]            = MakeBuf(bytes, true);
		std::memcpy(hbuf[i].map, data[i].data(), data[i].size() * 4);
	}
	// uniform view of b0 (binding 56): the whole 64 KiB window the translation may read
	Buf ubo = MakeBuf(65536, true);
	std::memset(ubo.map, 0, 65536);
	std::memcpy(ubo.map, data[0].data(), std::min<size_t>(data[0].size() * 4, 65536));
	const int written[3] = {4, 5, 7};
	Buf       table      = MakeBuf(16 * NB, true, true);
	Buf       bitmap[NB] {};
	std::memset(table.map, 0, 16 * NB);
	for (int i: written) {
		const uint32_t z = 256u * i, w = z + uint32_t(data[i].size() * 4);
		bitmap[i]        = MakeBuf(((w >> 7) + 1) * 4, true, true);
		uint32_t* e      = static_cast<uint32_t*>(table.map) + 4 * i;
		e[0] = uint32_t(bitmap[i].addr), e[1] = uint32_t(bitmap[i].addr >> 32), e[2] = z, e[3] = w;
	}
	pc[21] = uint32_t(table.addr), pc[22] = uint32_t(table.addr >> 32);

	VkDescriptorSetLayoutBinding lb[2] {};
	lb[0] = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NB, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[1] = {56, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	VkDescriptorSetLayoutCreateInfo dl {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	dl.bindingCount = 2;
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
	VkDescriptorPoolSize       ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NB}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}};
	VkDescriptorPoolCreateInfo dpci {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	dpci.maxSets       = 1;
	dpci.poolSizeCount = 2;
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
	VkDescriptorBufferInfo ui = {ubo.buf, 0, 65536};
	VkWriteDescriptorSet   wr[2] {};
	for (auto& w: wr) {
		w.sType  = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w.dstSet = ds;
	}
	wr[0].dstBinding = 0;  wr[0].descriptorCount = NB; wr[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; wr[0].pBufferInfo = bi;
	wr[1].dstBinding = 56; wr[1].descriptorCount = 1;  wr[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; wr[1].pBufferInfo = &ui;
	vkUpdateDescriptorSets(dev, 2, wr, 0, nullptr);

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

	// fresh inputs + cleared bitmaps, then one dispatch
	auto load = [&]() {
		for (int i: written) std::memset(bitmap[i].map, 0, bitmap[i].size);
		for (int i = 0; i < NB; i++) {
			VkBufferCopy c {0, 0, std::max<size_t>(data[i].size() * 4, 16)};
			vkCmdCopyBuffer(cmd, hbuf[i].buf, dbuf[i].buf, 1, &c);
		}
		Barrier();
	};
	auto record = [&](int k) {
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipes[k]);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
		vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 128, pc);
		vkCmdDispatch(cmd, 1, 1, 1);
	};
	Buf readback[NB] {};
	for (int i: written) readback[i] = MakeBuf(std::max<size_t>(data[i].size() * 4, 16), true);
	std::vector<uint32_t> out[2][NB], bits[2][NB];
	for (int k = 0; k < 2; k++) {
		Begin();
		load();
		record(k);
		Barrier();
		for (int i: written) {
			VkBufferCopy c {0, 0, readback[i].size};
			vkCmdCopyBuffer(cmd, dbuf[i].buf, readback[i].buf, 1, &c);
		}
		Submit();
		for (int i: written) {
			out[k][i].resize(readback[i].size / 4);
			std::memcpy(out[k][i].data(), readback[i].map, readback[i].size);
			bits[k][i].resize(bitmap[i].size / 4);
			std::memcpy(bits[k][i].data(), bitmap[i].map, bitmap[i].size);
		}
	}
	uint64_t bad = 0, changed = 0, dirty[2] = {0, 0};
	for (int i: written) {
		uint32_t diff = 0;
		for (size_t w = 0; w < out[0][i].size(); w++) {
			changed += w < data[i].size() && out[0][i][w] != data[i][w];
			if (out[0][i][w] != out[1][i][w]) {
				if (diff++ < 8)
					std::printf("MISMATCH b%d dword %zu: %08x (%g) vs %08x (%g)\n", i, w, out[0][i][w], F(out[0][i][w]),
					            out[1][i][w], F(out[1][i][w]));
			}
		}
		for (int k = 0; k < 2; k++)
			for (uint32_t w: bits[k][i]) dirty[k] += std::popcount(w);
		const bool bitmap_same = bits[0][i] == bits[1][i];
		std::printf("b%d: %zu dwords, %u differ, dirty bitmap %s\n", i, out[0][i].size(), diff,
		            bitmap_same ? "same" : "DIFFERS");
		bad += diff + (bitmap_same ? 0 : 1);
	}
	std::printf("compare: %llu dwords changed by A, dirty bits A %llu B %llu, mismatches %llu\n",
	            (unsigned long long)changed, (unsigned long long)dirty[0], (unsigned long long)dirty[1],
	            (unsigned long long)bad);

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
		for (int k = 0; k < 2; k++) ms[k].push_back((ts[2 * k + 1] - ts[2 * k]) * props.limits.timestampPeriod * 1e-6);
	}
	for (int k = 0; k < 2; k++) {
		std::sort(ms[k].begin(), ms[k].end());
		std::printf("%s: median %.3f ms  min %.3f ms  (%d runs)\n", k == 0 ? "A" : "B", ms[k][ms[k].size() / 2], ms[k][0], runs);
	}
	return bad != 0 ? 2 : 0;
}
