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

// ---- lightbench: UFC 6 tiled deferred lighting 0e9d8b7f, translation vs replacement ----
//   lightbench <a.spv> <b.spv> <dump dir> <dispatch n> <log> [runs] [seed]
// Inputs: <dump dir>\0e9d8b7fb18a29a8_<n>_b<i>.bin, the push-words and dispatch-inputs lines of the same run
// (groups: the GPU-written indirect count). Not dumped, made up the same for both shaders: the 19 images
// (G-buffer, SSAO, BRDF LUT, cookies, GI, RT, sun shadow, SSR, probe and sky cubemap arrays), random but
// with most pixels on material 0 so they reach every lighting section, and 4 linear samplers.
// Binding 56 (uniform) is buffer 11, the global flags. Outputs image_31[0..1] are rgba32f so nothing is
// rounded away; each shader runs twice, then A and B compare bit for bit (NaN equal to NaN).
static constexpr int      NB = 12;
static constexpr uint32_t W = 2560, H = 1440;

static std::vector<uint32_t> ReadDump(const std::string& path) {
	std::ifstream     f(path, std::ios::binary);
	std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	std::vector<uint32_t> w((b.size() + 3) / 4, 0);
	std::memcpy(w.data(), b.data(), b.size());
	return w;
}

static bool ReadLine(const char* log, const std::string& key, std::string& out) {
	std::ifstream f(log, std::ios::binary);
	std::string   line;
	while (std::getline(f, line)) {
		const auto at = line.find(key);
		if (at == std::string::npos) continue;
		out = line.substr(at + key.size());
		return true;
	}
	return false;
}

static uint16_t ToHalf(float f) {
	uint32_t u = U(f), s = (u >> 16) & 0x8000u;
	int      e = int((u >> 23) & 255) - 127 + 15;
	uint32_t m = u & 0x7fffffu;
	if (e <= 0) return uint16_t(s);
	if (e >= 31) return uint16_t(s | 0x7c00u);
	return uint16_t(s | (uint32_t(e) << 10) | (m >> 13));
}

struct Img {
	VkImage     img;
	VkImageView view;
	uint32_t    w, h, layers, mips;
};
static Img MakeImg(VkFormat fmt, uint32_t w, uint32_t h, uint32_t layers, uint32_t mips, VkImageUsageFlags usage, bool array) {
	Img               r {nullptr, nullptr, w, h, layers, mips};
	VkImageCreateInfo ci {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	ci.imageType   = VK_IMAGE_TYPE_2D;
	ci.format      = fmt;
	ci.extent      = {w, h, 1};
	ci.mipLevels   = mips;
	ci.arrayLayers = layers;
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
	vi.viewType         = array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
	vi.format           = fmt;
	vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, layers};
	CHECK(vkCreateImageView(dev, &vi, nullptr, &r.view));
	return r;
}

int main(int argc, char** argv) {
	if (argc < 6) {
		std::fprintf(stderr, "lightbench a.spv b.spv dumpdir n log [runs] [seed]\n");
		return 1;
	}
	const int  disp = std::atoi(argv[4]);
	const int  runs = argc > 6 ? std::atoi(argv[6]) : 11;
	const int  seed = argc > 7 ? std::atoi(argv[7]) : 5;
	uint32_t   pc[32];
	std::string rest;
	if (!ReadLine(argv[5], "push-words: cs 0e9d8b7fb18a29a8 #" + std::to_string(disp) + ":", rest)) {
		std::fprintf(stderr, "no push-words line for #%d\n", disp);
		return 1;
	}
	{
		const char* p = rest.c_str();
		for (int i = 0; i < 32; i++) {
			char* end = nullptr;
			pc[i]     = uint32_t(std::strtoul(p, &end, 16));
			p         = end;
		}
	}
	// group count: the dispatch-inputs block's "groups=" line, its gpu= (indirect, as the GPU wrote it) if there
	uint32_t groups = 0;
	{
		std::ifstream f(argv[5], std::ios::binary);
		std::string   line, key = "dispatch-inputs: cs 0e9d8b7fb18a29a8 #" + std::to_string(disp) + " ";
		bool          in = false;
		while (std::getline(f, line)) {
			if (line.find(key) != std::string::npos) in = true;
			else if (in && line.find("groups=") != std::string::npos) {
				const auto g = line.find("gpu=");
				groups       = uint32_t(std::strtoul(line.c_str() + (g != std::string::npos ? g + 4 : line.find("groups=") + 7), nullptr, 10));
				break;
			}
		}
	}
	if (groups == 0) {
		std::fprintf(stderr, "no group count for #%d\n", disp);
		return 1;
	}
	std::vector<uint32_t> data[NB];
	uint32_t              off[NB];
	for (int i = 0; i < NB; i++) {
		off[i] = (pc[i / 4] >> (8 * (i % 4))) & 255u;
		char name[64];
		std::snprintf(name, sizeof(name), "\\0e9d8b7fb18a29a8_%d_b%d.bin", disp, i);
		auto d = ReadDump(std::string(argv[3]) + name);
		if (d.empty()) {
			std::fprintf(stderr, "missing dump b%d\n", i);
			return 1;
		}
		data[i].assign((off[i] + d.size() * 4 + 3) / 4, 0);
		std::memcpy(reinterpret_cast<uint8_t*>(data[i].data()) + off[i], d.data(), d.size() * 4);
	}
	std::printf("dispatch #%d: %u groups, global flags %08x, seed %d\n", disp, groups, data[11][off[11] / 4], seed);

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
	f12.runtimeDescriptorArray = VK_TRUE;
	f12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
	VkPhysicalDeviceFeatures2 f2 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
	f2.features.robustBufferAccess                   = VK_TRUE;
	f2.features.shaderInt64                          = VK_TRUE;
	f2.features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
	f2.features.shaderStorageImageReadWithoutFormat  = VK_TRUE;
	f2.features.shaderImageGatherExtended            = VK_TRUE;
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

	Buf dbuf[NB];
	for (int i = 0; i < NB; i++) {
		const size_t bytes = std::max<size_t>(data[i].size() * 4, 16);
		dbuf[i]            = MakeBuf(bytes, false);
		Buf h              = MakeBuf(bytes, true);
		std::memcpy(h.map, data[i].data(), data[i].size() * 4);
		Begin();
		VkBufferCopy c {0, 0, bytes};
		vkCmdCopyBuffer(cmd, h.buf, dbuf[i].buf, 1, &c);
		Submit();
	}
	Buf ubo = MakeBuf(65536, true);
	std::memset(ubo.map, 0, 65536);
	std::memcpy(ubo.map, data[11].data(), std::min<size_t>(data[11].size() * 4, 65536));

	// ---- made-up images ----
	std::mt19937 rng(seed);
	auto         uni = [&](float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(rng); };
	std::vector<Img> all;   // for the layout change
	// rgba16f texel generator per image (x: channel 0..3)
	auto fill16 = [&](const Img& im, auto gen) {
		size_t texels = 0;
		for (uint32_t m = 0; m < im.mips; m++) texels += size_t((std::max)(im.w >> m, 1u)) * (std::max)(im.h >> m, 1u) * im.layers;
		Buf st = MakeBuf(texels * 8, true);
		auto* p = static_cast<uint16_t*>(st.map);
		for (size_t t = 0; t < texels; t++)
			for (int c = 0; c < 4; c++) p[4 * t + c] = ToHalf(gen(c));
		std::vector<VkBufferImageCopy> cps;
		size_t                         at = 0;
		for (uint32_t m = 0; m < im.mips; m++) {
			VkBufferImageCopy c {};
			c.bufferOffset     = at * 8;
			c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, im.layers};
			c.imageExtent      = {(std::max)(im.w >> m, 1u), (std::max)(im.h >> m, 1u), 1};
			cps.push_back(c);
			at += size_t(c.imageExtent.width) * c.imageExtent.height * im.layers;
		}
		Begin();
		vkCmdCopyBufferToImage(cmd, st.buf, im.img, VK_IMAGE_LAYOUT_GENERAL, uint32_t(cps.size()), cps.data());
		Submit();
	};
	auto general = [&](const Img& im) {
		Begin();
		VkImageMemoryBarrier b {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		b.dstAccessMask    = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
		b.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
		b.newLayout        = VK_IMAGE_LAYOUT_GENERAL;
		b.image            = im.img;
		b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, im.mips, 0, im.layers};
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
		Submit();
	};
	Img tex3[13];
	for (int i = 0; i < 13; i++) {
		tex3[i] = MakeImg(VK_FORMAT_R16G16B16A16_SFLOAT, W, H, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT, false);
		general(tex3[i]);
		if (i == 1)   // depth: 0.0005..1
			fill16(tex3[i], [&](int) { return uni(0.0005f, 1.0f); });
		else if (i == 2)   // .w: flags byte = probe flags << 4 | material, material 0 on 85% of pixels
			fill16(tex3[i], [&](int c) {
				if (c < 3) return uni(0.0f, 1.0f);
				const uint32_t mat = uni(0, 1) < 0.85f ? 0u : uint32_t(uni(0, 15.99f));
				return float((uint32_t(uni(0, 15.99f)) << 4) | mat) / 255.0f;
			});
		else if (i == 8 || i == 9)
			fill16(tex3[i], [&](int) { return uni(0.0f, 2.0f); });
		else
			fill16(tex3[i], [&](int) { return uni(0.0f, 1.0f); });
	}
	Img tex4[3];
	for (int i = 0; i < 3; i++) {
		tex4[i] = MakeImg(VK_FORMAT_R16G16B16A16_SFLOAT, 32, 32, 96, 6, VK_IMAGE_USAGE_SAMPLED_BIT, true);
		general(tex4[i]);
		fill16(tex4[i], [&](int) { return uni(0.0f, 2.0f); });
	}
	Img tex10 = MakeImg(VK_FORMAT_R32G32B32A32_UINT, W, H, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT, false);
	general(tex10);
	{
		Buf   st = MakeBuf(size_t(W) * H * 16, true);
		auto* p  = static_cast<uint32_t*>(st.map);
		for (size_t t = 0; t < size_t(W) * H * 4; t++) p[t] = uint32_t(rng());
		Begin();
		VkBufferImageCopy c {};
		c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		c.imageExtent      = {W, H, 1};
		vkCmdCopyBufferToImage(cmd, st.buf, tex10.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
		Submit();
	}
	Img outs[2];
	for (auto& o: outs) {
		o = MakeImg(VK_FORMAT_R32G32B32A32_SFLOAT, W, H, 1, 1, VK_IMAGE_USAGE_STORAGE_BIT, false);
		general(o);
	}
	VkSampler samp[4];
	for (int i = 0; i < 4; i++) {
		VkSamplerCreateInfo si {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
		si.magFilter = si.minFilter = VK_FILTER_LINEAR;
		si.mipmapMode                = VK_SAMPLER_MIPMAP_MODE_LINEAR;
		si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		si.maxLod                    = 16.0f;
		CHECK(vkCreateSampler(dev, &si, nullptr, &samp[i]));
	}

	VkDescriptorSetLayoutBinding lb[7] {};
	lb[0] = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NB, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[1] = {56, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[2] = {3, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 13, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[3] = {4, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 3, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[4] = {10, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[5] = {31, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[6] = {49, VK_DESCRIPTOR_TYPE_SAMPLER, 4, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	VkDescriptorSetLayoutCreateInfo dl {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	dl.bindingCount = 7;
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
	VkDescriptorPoolSize ps[5] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NB}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
	                              {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 17}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2},
	                              {VK_DESCRIPTOR_TYPE_SAMPLER, 4}};
	VkDescriptorPoolCreateInfo dpci {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	dpci.maxSets       = 1;
	dpci.poolSizeCount = 5;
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
	VkDescriptorImageInfo  i3[13], i4[3], i10, io[2], is[4];
	for (int i = 0; i < 13; i++) i3[i] = {VK_NULL_HANDLE, tex3[i].view, VK_IMAGE_LAYOUT_GENERAL};
	for (int i = 0; i < 3; i++) i4[i] = {VK_NULL_HANDLE, tex4[i].view, VK_IMAGE_LAYOUT_GENERAL};
	i10 = {VK_NULL_HANDLE, tex10.view, VK_IMAGE_LAYOUT_GENERAL};
	for (int i = 0; i < 2; i++) io[i] = {VK_NULL_HANDLE, outs[i].view, VK_IMAGE_LAYOUT_GENERAL};
	for (int i = 0; i < 4; i++) is[i] = {samp[i], VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
	VkWriteDescriptorSet wr[7] {};
	for (auto& w: wr) {
		w.sType  = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w.dstSet = ds;
	}
	wr[0].dstBinding = 0;  wr[0].descriptorCount = NB; wr[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; wr[0].pBufferInfo = bi;
	wr[1].dstBinding = 56; wr[1].descriptorCount = 1;  wr[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; wr[1].pBufferInfo = &ui;
	wr[2].dstBinding = 3;  wr[2].descriptorCount = 13; wr[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; wr[2].pImageInfo = i3;
	wr[3].dstBinding = 4;  wr[3].descriptorCount = 3;  wr[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; wr[3].pImageInfo = i4;
	wr[4].dstBinding = 10; wr[4].descriptorCount = 1;  wr[4].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; wr[4].pImageInfo = &i10;
	wr[5].dstBinding = 31; wr[5].descriptorCount = 2;  wr[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; wr[5].pImageInfo = io;
	wr[6].dstBinding = 49; wr[6].descriptorCount = 4;  wr[6].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; wr[6].pImageInfo = is;
	vkUpdateDescriptorSets(dev, 7, wr, 0, nullptr);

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

	auto clear = [&]() {
		VkClearColorValue       cv {};
		cv.uint32[0] = cv.uint32[1] = cv.uint32[2] = cv.uint32[3] = 0x7fc0dead;   // a NaN nobody writes
		VkImageSubresourceRange rg {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		for (auto& o: outs) vkCmdClearColorImage(cmd, o.img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rg);
		Barrier();
	};
	auto record = [&](int k) {
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipes[k]);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
		vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 128, pc);
		vkCmdDispatch(cmd, groups, 1, 1);
	};
	Buf ib[2];
	for (int i = 0; i < 2; i++) ib[i] = MakeBuf(size_t(W) * H * 16, true);
	std::vector<uint32_t> res[4][2];
	for (int r = 0; r < 4; r++) {
		Begin();
		clear();
		record(r / 2);
		Barrier();
		for (int i = 0; i < 2; i++) {
			VkBufferImageCopy c {};
			c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
			c.imageExtent      = {W, H, 1};
			vkCmdCopyImageToBuffer(cmd, outs[i].img, VK_IMAGE_LAYOUT_GENERAL, ib[i].buf, 1, &c);
		}
		Submit();
		for (int i = 0; i < 2; i++) {
			res[r][i].resize(size_t(W) * H * 4);
			std::memcpy(res[r][i].data(), ib[i].map, ib[i].size);
		}
	}
	auto same = [](uint32_t a, uint32_t b) { return a == b || ((a & 0x7fffffffu) > 0x7f800000u && (b & 0x7fffffffu) > 0x7f800000u); };
	{
		uint64_t wrote[2] = {0, 0}, nan = 0;
		for (int i = 0; i < 2; i++)
			for (size_t p = 0; p < size_t(W) * H; p++) {
				wrote[i] += res[0][i][4 * p] != 0x7fc0deadu;
				nan += res[0][i][4 * p] != 0x7fc0deadu && (res[0][i][4 * p] & 0x7fffffffu) > 0x7f800000u;
			}
		std::printf("A wrote %llu texels to 31[0], %llu to 31[1], %llu NaN\n", (unsigned long long)wrote[0], (unsigned long long)wrote[1],
		            (unsigned long long)nan);
	}
	auto cmp = [&](int x, int y, const char* what) {
		uint64_t total = 0;
		std::printf("-- %s\n", what);
		for (int i = 0; i < 2; i++) {
			uint64_t d = 0, ulp1 = 0;
			double   maxrel = 0;
			size_t   shown  = 0;
			for (size_t c = 0; c < size_t(W) * H * 4; c++) {
				const uint32_t a = res[x][i][c], b = res[y][i][c];
				if (same(a, b)) continue;
				d++;
				const int64_t ul = std::llabs(int64_t(int32_t(a)) - int64_t(int32_t(b)));
				ulp1 += ul <= 1;
				const double fa = F(a), fb = F(b), den = (std::max)(std::fabs(fa), std::fabs(fb));
				if (den > 0 && std::isfinite(fa) && std::isfinite(fb)) maxrel = (std::max)(maxrel, std::fabs(fa - fb) / den);
				if (shown++ < 4)
					std::printf("  31[%d] at %zu,%zu.%zu: %08x (%g) vs %08x (%g)\n", i, (c / 4) % W, (c / 4) / W, c % 4, a, fa, b, fb);
			}
			std::printf("31[%d]: %llu channels differ (%llu by 1 ulp), max relative %g\n", i, (unsigned long long)d,
			            (unsigned long long)ulp1, maxrel);
			total += d;
		}
		return total;
	};
	cmp(0, 1, "A vs A");
	cmp(2, 3, "B vs B");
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
			clear();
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
