#define NOMINMAX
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
	FN(vkGetPipelineExecutablePropertiesKHR) FN(vkGetPipelineExecutableStatisticsKHR)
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
};
static Buf MakeBuf(size_t size, bool host) {
	Buf                b {};
	VkBufferCreateInfo ci {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	ci.size  = size;
	ci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	CHECK(vkCreateBuffer(dev, &ci, nullptr, &b.buf));
	VkMemoryRequirements mr;
	vkGetBufferMemoryRequirements(dev, b.buf, &mr);
	VkMemoryAllocateInfo ai {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.allocationSize  = mr.size;
	ai.memoryTypeIndex = MemType(mr.memoryTypeBits, host ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
	                                                     : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	VkDeviceMemory mem;
	CHECK(vkAllocateMemory(dev, &ai, nullptr, &mem));
	CHECK(vkBindBufferMemory(dev, b.buf, mem, 0));
	if (host) CHECK(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &b.map));
	b.size = size;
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


// clothbench: runs two SPIR-V versions of UFC 6 cs 11699e14b6c65766 (the cloth solver: the Kyty translation
// and a replacement) on dispatch inputs captured in a fight (KYTY_DEBUG_DISPATCH_INPUTS_SAVE dumps), compares
// every written buffer bit for bit and times both with GPU timestamps.
//   clothbench <a.spv> <b.spv> <dump dir> <bases.txt> <index|all> [timing runs] [repeat] [cb<n>=<value>...]
// Interface (from the translation): set 0 binding 0 = 23 storage buffers, binding 56 = 1 uniform buffer
// (buffer 0, the constants); 128-byte push block: PC[0..5] byte adjustments (8 bits each), PC[6..13] the
// strides of buffers 0,1,2,3,4,5,6,7,9,11,12,13,14,16,18,22 (16 bits each), PC[14..20] the
// stride|format<<14|selectors<<21 words of buffers 8,10,15,17,19,20,21. One workgroup.
// Strides and formats are not in the dumps: they follow from the accesses and sizes (NOTES.md).
// Buffer 1 (25 MiB, scalar reads of an anchor transform) is not dumped: a fixed pseudo-random fill.
static const uint32_t kStrideOf[16] = {0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 12, 13, 14, 16, 18, 22};
static const uint32_t kFormatOf[7]  = {8, 10, 15, 17, 19, 20, 21};

static std::vector<uint8_t> ReadFile(const std::string& p) {
	std::ifstream f(p, std::ios::binary);
	return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

struct Dispatch {
	int                   index = 0;
	uint64_t              base[23] {}, size[23] {};
	std::vector<uint8_t>  data[23];   // placed at the adjustment
	uint32_t              adj[23] {}, range[23] {};
	uint32_t              pc[32] {};
};

static uint32_t Stride(uint32_t b) {
	switch (b) {
		case 2: case 6: case 11: case 12: case 13: case 14: case 18: return 4;
		case 3: case 4: case 7: return 12;
		case 5: return 8;
		case 9: return 556;
		case 22: return 16;
		default: return 0;
	}
}
static uint32_t FormatWord(uint32_t b) {
	const uint32_t fmt = (b == 15 || b == 17) ? 11u /* 16 UInt */ : 13u /* 16 Float */;
	return 2u | (fmt << 14) | (1244u << 21); // stride 2, dst_sel XYZW
}

static bool LoadDispatch(Dispatch& d, const std::string& dir, const std::vector<std::string>& line) {
	d.index = std::atoi(line[0].c_str());
	for (int k = 0; k < 23; k++) {
		d.base[k] = std::strtoull(line[1 + 2 * k].c_str(), nullptr, 16);
		d.size[k] = std::strtoull(line[2 + 2 * k].c_str(), nullptr, 16);
		d.adj[k]  = uint32_t(d.base[k] & 63);
		d.range[k] = uint32_t((d.size[k] + d.adj[k]) & ~3ull);
		std::vector<uint8_t> bytes;
		if (k == 1) {
			bytes.resize(d.size[k]);
			uint32_t x = 12345;
			for (size_t i = 0; i + 4 <= bytes.size(); i += 4) {
				x = x * 1664525u + 1013904223u;
				const float v = (float(x >> 8) / 16777216.0f) * 4.0f - 2.0f;
				std::memcpy(&bytes[i], &v, 4);
			}
		} else {
			bytes = ReadFile(dir + "/11699e14b6c65766_" + line[0] + "_b" + std::to_string(k) + ".bin");
			if (bytes.size() != (d.size[k] & ~3ull)) {
				std::fprintf(stderr, "dispatch %d buffer %d: file %zu bytes, log size 0x%llx\n", d.index, k, bytes.size(),
				             (unsigned long long)d.size[k]);
				if (bytes.empty()) return false;
			}
		}
		d.data[k].assign(std::max<size_t>(d.range[k], 16) + 64, 0);
		std::memcpy(d.data[k].data() + d.adj[k], bytes.data(), std::min<size_t>(bytes.size(), d.data[k].size() - d.adj[k]));
	}
	for (int k = 0; k < 23; k++) d.pc[k / 4] |= d.adj[k] << ((k % 4) * 8);
	for (int k = 0; k < 16; k++) d.pc[6 + k / 2] |= (Stride(kStrideOf[k]) & 0x3fff) << ((k % 2) * 16);
	for (int k = 0; k < 7; k++) d.pc[14 + k] = FormatWord(kFormatOf[k]);
	return true;
}

int main(int argc, char** argv) {
	if (argc < 6) {
		std::fprintf(stderr, "clothbench a.spv b.spv dumpdir bases.txt index|all [runs] [repeat]\n");
		return 1;
	}
	const std::string which = argv[5];
	const int runs   = argc > 6 ? std::atoi(argv[6]) : 5;
	const int repeat = argc > 7 ? std::atoi(argv[7]) : 1;
	// cb<n>=<value> arguments override constant-buffer dwords (cost-split experiments, outputs then differ
	// from the game's)
	std::vector<std::pair<uint32_t, uint32_t>> cb_override;
	for (int i = 8; i < argc; i++)
		if (std::strncmp(argv[i], "cb", 2) == 0 && std::strchr(argv[i], '='))
			cb_override.push_back({uint32_t(std::atoi(argv[i] + 2)), uint32_t(std::strtoul(std::strchr(argv[i], '=') + 1, nullptr, 0))});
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
	f12.pNext = &f13;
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


	// the dispatches
	std::vector<Dispatch> list;
	{
		std::ifstream f(argv[4]);
		std::string   l;
		while (std::getline(f, l)) {
			std::vector<std::string> w;
			size_t p = 0;
			while (p < l.size()) {
				size_t q = l.find(' ', p);
				if (q == std::string::npos) q = l.size();
				if (q > p) w.push_back(l.substr(p, q - p));
				p = q + 1;
			}
			if (w.size() != 47) continue;
			if (which != "all" && which != w[0]) continue;
			Dispatch d;
			if (LoadDispatch(d, argv[3], w)) {
				for (auto [i, v]: cb_override) std::memcpy(d.data[0].data() + d.adj[0] + 4 * i, &v, 4);
				list.push_back(std::move(d));
			}
		}
	}
	if (list.empty()) {
		std::fprintf(stderr, "no dispatch\n");
		return 1;
	}

	VkDescriptorSetLayoutBinding lb[2] {};
	lb[0] = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 23, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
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
	VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 23}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}};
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

	// buffers sized for the largest dispatch
	size_t cap[23] {};
	for (auto& d: list)
		for (int k = 0; k < 23; k++) cap[k] = std::max(cap[k], d.data[k].size());
	Buf dbuf[23], hbuf[23];
	for (int k = 0; k < 23; k++) {
		dbuf[k] = MakeBuf(cap[k], false);
		hbuf[k] = MakeBuf(cap[k], true);
	}
	VkQueryPoolCreateInfo qpci {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
	qpci.queryType  = VK_QUERY_TYPE_TIMESTAMP;
	qpci.queryCount = 4;
	VkQueryPool qp;
	CHECK(vkCreateQueryPool(dev, &qpci, nullptr, &qp));
	const int written[3] = {4, 5, 7};

	uint64_t total_bad = 0;
	double   sum[2] {};
	std::map<uint32_t, std::pair<double, double>> by_substeps; // cb[21] -> sums
	std::map<uint32_t, int> count_substeps;
	for (auto& d: list) {
		VkDescriptorBufferInfo bi[23];
		for (int k = 0; k < 23; k++) bi[k] = {dbuf[k].buf, 0, d.range[k] == 0 ? VK_WHOLE_SIZE : d.range[k]};
		VkDescriptorBufferInfo ub {dbuf[0].buf, 0, std::min<VkDeviceSize>(d.range[0], 65536)};
		VkWriteDescriptorSet wr[2] {};
		for (auto& w: wr) {
			w.sType  = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			w.dstSet = ds;
		}
		wr[0].dstBinding = 0;  wr[0].descriptorCount = 23; wr[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; wr[0].pBufferInfo = bi;
		wr[1].dstBinding = 56; wr[1].descriptorCount = 1;  wr[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; wr[1].pBufferInfo = &ub;
		CHECK(vkQueueWaitIdle(queue));
		vkUpdateDescriptorSets(dev, 2, wr, 0, nullptr);
		for (int k = 0; k < 23; k++) std::memcpy(hbuf[k].map, d.data[k].data(), d.data[k].size());
		auto upload = [&]() {
			for (int k = 0; k < 23; k++) {
				VkBufferCopy c {0, 0, d.data[k].size()};
				vkCmdCopyBuffer(cmd, hbuf[k].buf, dbuf[k].buf, 1, &c);
			}
			Barrier();
		};
		auto record = [&](int k) {
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipes[k]);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
			vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 128, d.pc);
			vkCmdDispatch(cmd, 1, 1, 1);
		};
		// outputs: the written buffers after `repeat` chained dispatches (each run feeds the next)
		std::vector<uint8_t> out[2][3];
		Buf rb[3];
		for (int j = 0; j < 3; j++) rb[j] = MakeBuf(d.data[written[j]].size(), true);
		for (int k = 0; k < 2; k++) {
			Begin();
			upload();
			for (int r = 0; r < repeat; r++) {
				record(k);
				Barrier();
			}
			for (int j = 0; j < 3; j++) {
				VkBufferCopy c {0, 0, d.data[written[j]].size()};
				vkCmdCopyBuffer(cmd, dbuf[written[j]].buf, rb[j].buf, 1, &c);
			}
			Submit();
			for (int j = 0; j < 3; j++) {
				out[k][j].resize(d.data[written[j]].size());
				std::memcpy(out[k][j].data(), rb[j].map, out[k][j].size());
			}
		}
		uint64_t bad = 0, changed = 0;
		for (int j = 0; j < 3; j++) {
			const auto& a = out[0][j];
			const auto& b = out[1][j];
			const auto& in = d.data[written[j]];
			for (size_t w = d.adj[written[j]] / 4 * 4; w + 4 <= d.range[written[j]]; w += 4) {
				uint32_t x, y, z;
				std::memcpy(&x, &a[w], 4);
				std::memcpy(&y, &b[w], 4);
				std::memcpy(&z, &in[w], 4);
				changed += x != z;
				if (x != y && bad++ < 5)
					std::printf("  MISMATCH dispatch %d buffer %d byte %zu: %08x vs %08x (input %08x)\n", d.index, written[j], w, x, y, z);
			}
		}
		total_bad += bad;
		// timing: A and B alternate, inputs restored before each
		std::vector<double> ms[2];
		for (int r = 0; r < runs; r++) {
			for (int k = 0; k < 2; k++) {
				Begin();
				vkCmdResetQueryPool(cmd, qp, 0, 4);
				upload();
				vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 0);
				record(k);
				vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1);
				Submit();
				uint64_t ts[2];
				CHECK(vkGetQueryPoolResults(dev, qp, 0, 2, sizeof(ts), ts, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
				ms[k].push_back((ts[1] - ts[0]) * props.limits.timestampPeriod * 1e-6);
			}
		}
		for (int k = 0; k < 2; k++) std::sort(ms[k].begin(), ms[k].end());
		uint32_t cbw[48] {};
		std::memcpy(cbw, d.data[0].data() + d.adj[0], std::min<size_t>(192, d.size[0]));
		const double a = ms[0][ms[0].size() / 2], b = ms[1][ms[1].size() / 2];
		std::printf("dispatch %5d: particles %u substeps %2u iters %u/%u batches %u colliders %u  changed %6llu words, "
		            "mismatches %llu  A %.3f ms  B %.3f ms\n",
		            d.index, cbw[0], cbw[21], cbw[2], cbw[3], cbw[1], cbw[44], (unsigned long long)changed,
		            (unsigned long long)bad, a, b);
		sum[0] += a;
		sum[1] += b;
		by_substeps[cbw[21]].first += a;
		by_substeps[cbw[21]].second += b;
		count_substeps[cbw[21]]++;
	}
	for (auto& [s, v]: by_substeps)
		std::printf("substeps %2u: %3d dispatches, mean A %.3f ms  B %.3f ms\n", s, count_substeps[s], v.first / count_substeps[s],
		            v.second / count_substeps[s]);
	std::printf("total: %zu dispatches, mismatches %llu, mean A %.3f ms  B %.3f ms\n", list.size(),
	            (unsigned long long)total_bad, sum[0] / list.size(), sum[1] / list.size());
	return total_bad != 0 ? 2 : 0;
}
