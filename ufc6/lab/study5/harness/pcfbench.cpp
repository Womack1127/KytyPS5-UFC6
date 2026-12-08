// pcfbench: runs two SPIR-V versions of UFC 6 shader 0df40019 (the Kyty translation and a replacement)
// on the same synthetic inputs, compares every output, and times both with GPU timestamps.
//   pcfbench <a.spv> <b.spv> [config 0..3] [timing runs]
// Interface (from the translation): set 0, binding 0 = 10 storage buffers, 3 = 2 sampled images,
// 24 = 1 sampled image (8192^2 D16 shadow atlas), 49 = 1 sampler; 128-byte push block; 32 threads,
// required subgroup size 32 (as the renderer creates it).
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

struct Img {
	VkImage     img;
	VkImageView view;
};
static Img MakeImage(uint32_t w, uint32_t h, VkFormat fmt, const void* data, size_t bytes, bool depth) {
	Img               im {};
	VkImageCreateInfo ci {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	ci.imageType   = VK_IMAGE_TYPE_2D;
	ci.format      = fmt;
	ci.extent      = {w, h, 1};
	ci.mipLevels   = 1;
	ci.arrayLayers = 1;
	ci.samples     = VK_SAMPLE_COUNT_1_BIT;
	ci.tiling      = VK_IMAGE_TILING_OPTIMAL;
	ci.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	CHECK(vkCreateImage(dev, &ci, nullptr, &im.img));
	VkMemoryRequirements mr;
	vkGetImageMemoryRequirements(dev, im.img, &mr);
	VkMemoryAllocateInfo ai {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.allocationSize  = mr.size;
	ai.memoryTypeIndex = MemType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	VkDeviceMemory mem;
	CHECK(vkAllocateMemory(dev, &ai, nullptr, &mem));
	CHECK(vkBindImageMemory(dev, im.img, mem, 0));
	const VkImageAspectFlags aspect = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
	Buf staging = MakeBuf(bytes, true);
	std::memcpy(staging.map, data, bytes);
	Begin();
	VkImageMemoryBarrier ib {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	ib.image               = im.img;
	ib.subresourceRange    = {aspect, 0, 1, 0, 1};
	ib.oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
	ib.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	ib.dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
	                     nullptr, 1, &ib);
	VkBufferImageCopy region {};
	region.imageSubresource = {aspect, 0, 0, 1};
	region.imageExtent      = {w, h, 1};
	vkCmdCopyBufferToImage(cmd, staging.buf, im.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	ib.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	ib.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
	                     nullptr, 1, &ib);
	Submit();
	VkImageViewCreateInfo vi {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	vi.image            = im.img;
	vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
	vi.format           = fmt;
	vi.subresourceRange = {aspect, 0, 1, 0, 1};
	CHECK(vkCreateImageView(dev, &vi, nullptr, &im.view));
	return im;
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

// ---- scene ----
struct Scene {
	uint32_t gx = 320, gy = 180;    // workgroups (8x8 tiles), 2560x1440
	uint32_t width = 2560, height = 1440;
	std::vector<uint32_t> b[10];
	uint32_t pc[32] {};
	std::vector<float>    depth;    // R32F
	std::vector<float>    normal;   // RGBA32F
	std::vector<uint16_t> atlas;    // D16 8192^2
};

static void BuildScene(Scene& s, int config) {
	std::mt19937 rng(1234 + config);
	auto uni = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
	auto iuni = [&](uint32_t a, uint32_t b) { return std::uniform_int_distribution<uint32_t>(a, b)(rng); };
	const uint32_t tiles = s.gx * s.gy;
	const uint32_t maxLights = config == 1 ? 16 : 8, numLights = 256;
	// byte offsets of the buffers in their bindings (multiple of 4 here)
	const uint32_t off[10] = {16, 4, 8, 0, 12, 4, 0, 8, 4, 0};
	s.pc[0] = off[0] | off[1] << 8 | off[2] << 16 | off[3] << 24;
	s.pc[1] = off[4] | off[5] << 8 | off[6] << 16 | off[7] << 24;
	s.pc[2] = off[8] | off[9] << 8;
	const uint32_t stride0 = 16; // material row stride (bytes)
	s.pc[3] = stride0;
	// b0: constants
	std::vector<uint32_t> cb(1024, 0);
	cb[0] = U(1.0f); cb[5] = U(1.0f); cb[10] = U(1.0f); cb[15] = U(1.0f); // P = (fx, -fy, depth)
	cb[16] = U(1.0f / s.width); cb[17] = U(1.0f / s.height);
	cb[19] = U(0.002f);                 // receiver bias
	cb[20] = U(8192.0f);                // atlas texels
	cb[22] = U(1.0f / 8192.0f);         // texel size
	cb[25] = s.gx;                      // group stride
	cb[27] = maxLights;                 // light slots per tile
	cb[28] = 0; cb[30] = 0; cb[31] = 0; cb[32] = 0; cb[66] = 0;
	cb[64] = s.width - 3; cb[65] = s.height - 5; // last column/row tiles are partly outside
	for (uint32_t i = 68; i < 548; i++) cb[i] = U(uni(0.0f, 0.125f)); // PCF kernel table
	const uint32_t N0 = config == 1 ? 8 : 4, N1 = config == 1 ? 6 : 6;
	cb[548] = N0; cb[549] = 0;  cb[550] = N0;     // config 0: N, table start, row pitch
	cb[552] = N1; cb[553] = 40; cb[554] = N1 + 1; // config 1
	if (config == 2) cb[553] = 120;                   // table outside the cached prefix: slow path
	cb[558] = config == 3 ? 0u : 16u * 400000u;  // mask capacity (slots*16); 0 = every mask overflows
	// material frame rows 178.. (byte rows of stride0)
	s.b[0].assign(off[0] / 4 + 1024 + 0, 0);
	for (uint32_t i = 0; i < 1024; i++) s.b[0][off[0] / 4 + i] = cb[i];
	for (uint32_t r = 178; r < 196; r++)
		for (uint32_t j = 0; j < 3; j++) {
			const uint32_t a = (r * stride0 + 4 * j + off[0]) / 4;
			if (a >= s.b[0].size()) s.b[0].resize(a + 1, 0);
			s.b[0][a] = U(j == (r % 3) ? uni(0.7f, 1.0f) : uni(-0.3f, 0.3f));
		}
	// b1: tile list (identity: entry gid = (x << 16) | y)
	s.b[1].assign(off[1] / 4 + tiles, 0);
	for (uint32_t y = 0; y < s.gy; y++)
		for (uint32_t x = 0; x < s.gx; x++) s.b[1][off[1] / 4 + x + s.gx * y] = (x << 16) | y;
	// b2: light count per tile, b3: byte light indices
	s.b[2].assign(off[2] / 4 + tiles, 0);
	s.b[3].assign(off[3] / 4 + tiles * (maxLights / 4), 0);
	for (uint32_t t = 0; t < tiles; t++) {
		const uint32_t n = iuni(0, maxLights);
		s.b[2][off[2] / 4 + t] = n;
		for (uint32_t i = 0; i < n; i++)
			s.b[3][off[3] / 4 + t * (maxLights / 4) + i / 4] |= iuni(0, numLights - 1) << (8 * (i % 4));
	}
	// b4: lights (32 dwords), b5: shadow data (52 dwords), one per light
	s.b[4].assign(off[4] / 4 + numLights * 32, 0);
	s.b[5].assign(off[5] / 4 + numLights * 52, 0);
	for (uint32_t l = 0; l < numLights; l++) {
		uint32_t* L = &s.b[4][off[4] / 4 + l * 32];
		L[0] = U(uni(-1.2f, 1.2f)); L[1] = U(uni(-1.2f, 1.2f)); L[2] = U(uni(-0.5f, 0.6f));
		L[3] = U(uni(0.5f, 3.0f));  // 1/range^2-ish
		L[7] = U(uni(0.001f, 0.05f));
		L[8] = iuni(0, 1) << 13;    // PCF kernel select
		L[11] = l;                  // shadow index
		float dx = uni(-1, 1), dy = uni(-1, 1), dz = uni(-1, 1), n = std::sqrt(dx * dx + dy * dy + dz * dz) + 1e-3f;
		L[12] = U(dx / n); L[13] = U(dy / n); L[14] = U(dz / n);
		uint32_t* S = &s.b[5][off[5] / 4 + l * 52];
		const float sc = uni(0.08f, 0.2f);
		S[0] = U(1.0f); S[1] = U(uni(-0.1f, 0.1f)); S[5] = U(1.0f); S[6] = U(uni(-0.1f, 0.1f));
		S[10] = U(0.5f); S[11] = U(0.25f); S[15] = U(1.0f); S[14] = U(uni(-0.05f, 0.05f));
		S[19] = U(uni(0.5f, 1.0f));
		S[20] = U(uni(0.5f, 3.0f)); S[21] = U(uni(0.0f, 0.8f)); // cone scale / bias
		S[22] = U(1.0f); S[23] = U(0.0f);
		S[24] = U(uni(0.1f, 0.9f)); S[25] = U(uni(0.1f, 0.9f)); S[50] = U(sc); S[51] = U(sc);
	}
	s.b[6].assign(64, 0);                                                     // atomic counter at dword 1
	s.b[7].assign(off[7] / 4 + 16 * 400000 + 64, 0xdeadbeefu);                 // masks
	s.b[8].assign(off[8] / 4 + tiles * maxLights + 64, 0xdeadbeefu);          // per-tile light records
	s.b[9].assign(off[9] / 4 + tiles + 64, 0xdeadbeefu);                      // per-tile record count
	// images
	s.depth.resize(size_t(s.width) * s.height);
	s.normal.resize(size_t(s.width) * s.height * 4);
	for (uint32_t y = 0; y < s.height; y++)
		for (uint32_t x = 0; x < s.width; x++) {
			const size_t i     = size_t(y) * s.width + x;
			const bool   sky   = ((x / 8 + y / 8) % 23) == 0 || (x / 64 == 5 && (x + y) % 3 == 0);
			s.depth[i]         = sky ? 0.0f : uni(0.05f, 1.0f);
			s.normal[i * 4 + 0] = uni(0.0f, 1.0f);
			s.normal[i * 4 + 1] = uni(0.0f, 1.0f);
			s.normal[i * 4 + 2] = uni(0.0f, 1.0f);
			s.normal[i * 4 + 3] = uni(0.0f, 1.0f);
		}
	s.atlas.resize(size_t(8192) * 8192);
	std::uniform_int_distribution<uint32_t> d16(0, 65535);
	for (size_t i = 0; i < s.atlas.size(); i++) {
		// smooth-ish depth with noise, so that PCF regions are partly lit
		const uint32_t x = i % 8192, y = uint32_t(i / 8192);
		const float    base = 0.5f + 0.3f * std::sin(x * 0.01f) * std::cos(y * 0.013f);
		s.atlas[i] = uint16_t(std::clamp(base + (d16(rng) / 65535.0f - 0.5f) * 0.2f, 0.0f, 1.0f) * 65535.0f);
	}
}

struct Pipe {
	VkPipeline pipe;
};

int main(int argc, char** argv) {
	if (argc < 3) {
		std::fprintf(stderr, "pcfbench a.spv b.spv [config] [runs]\n");
		return 1;
	}
	const int config = argc > 3 ? std::atoi(argv[3]) : 0;
	const int runs   = argc > 4 ? std::atoi(argv[4]) : 20;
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
	std::printf("device %s, config %d\n", props.deviceName, config);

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

	Scene s;
	BuildScene(s, config);
	// device buffers + host mirrors
	Buf dbuf[10], hbuf[10];
	for (int i = 0; i < 10; i++) {
		const size_t bytes = std::max<size_t>(s.b[i].size() * 4, 16);
		dbuf[i]            = MakeBuf(bytes, false);
		hbuf[i]            = MakeBuf(bytes, true);
	}
	// KYTY_GPU_DIRTY_TRACK: table entry k = {bitmap address lo, hi, byte offset, tracked bytes} for the
	// written buffers 6-9; a nonzero offset (256 * k) exercises the offset add. One bitmap bit per dword.
	Buf      table = MakeBuf(16 * 10, true, true);
	Buf      bitmap[10] {};
	uint32_t pc[32];
	std::memcpy(pc, s.pc, sizeof(pc));
	std::memset(table.map, 0, 16 * 10);
	for (int i = 6; i < 10; i++) {
		const uint32_t z = 256u * i, w = z + uint32_t(s.b[i].size() * 4);
		bitmap[i]        = MakeBuf(((w >> 7) + 1) * 4, true, true);
		uint32_t* e      = static_cast<uint32_t*>(table.map) + 4 * i;
		e[0] = uint32_t(bitmap[i].addr), e[1] = uint32_t(bitmap[i].addr >> 32), e[2] = z, e[3] = w;
	}
	pc[8] = uint32_t(table.addr), pc[9] = uint32_t(table.addr >> 32);
	Img depth  = MakeImage(s.width, s.height, VK_FORMAT_R32_SFLOAT, s.depth.data(), s.depth.size() * 4, false);
	Img normal = MakeImage(s.width, s.height, VK_FORMAT_R32G32B32A32_SFLOAT, s.normal.data(), s.normal.size() * 4, false);
	Img atlas  = MakeImage(8192, 8192, VK_FORMAT_D16_UNORM, s.atlas.data(), s.atlas.size() * 2, true);
	VkSamplerCreateInfo sci {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
	sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sci.compareEnable = VK_TRUE;
	sci.compareOp     = VK_COMPARE_OP_LESS_OR_EQUAL;
	sci.maxLod        = 0.0f;
	VkSampler sampler;
	CHECK(vkCreateSampler(dev, &sci, nullptr, &sampler));

	VkDescriptorSetLayoutBinding lb[4] {};
	lb[0] = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 10, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[1] = {3, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[2] = {24, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[3] = {49, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	VkDescriptorSetLayoutCreateInfo dl {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	dl.bindingCount = 4;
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
	VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 10}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 3},
	                              {VK_DESCRIPTOR_TYPE_SAMPLER, 1}};
	VkDescriptorPoolCreateInfo dpci {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	dpci.maxSets       = 1;
	dpci.poolSizeCount = 3;
	dpci.pPoolSizes    = ps;
	VkDescriptorPool dp;
	CHECK(vkCreateDescriptorPool(dev, &dpci, nullptr, &dp));
	VkDescriptorSetAllocateInfo dsai {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
	dsai.descriptorPool     = dp;
	dsai.descriptorSetCount = 1;
	dsai.pSetLayouts        = &dsl;
	VkDescriptorSet ds;
	CHECK(vkAllocateDescriptorSets(dev, &dsai, &ds));
	VkDescriptorBufferInfo bi[10];
	for (int i = 0; i < 10; i++) bi[i] = {dbuf[i].buf, 0, s.b[i].size() * 4};
	VkDescriptorImageInfo ii3[2] = {{VK_NULL_HANDLE, depth.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
	                                {VK_NULL_HANDLE, normal.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
	VkDescriptorImageInfo ii24  = {VK_NULL_HANDLE, atlas.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
	VkDescriptorImageInfo iis   = {sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
	VkWriteDescriptorSet  wr[4] {};
	for (auto& w: wr) {
		w.sType  = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w.dstSet = ds;
	}
	wr[0].dstBinding = 0;  wr[0].descriptorCount = 10; wr[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; wr[0].pBufferInfo = bi;
	wr[1].dstBinding = 3;  wr[1].descriptorCount = 2;  wr[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; wr[1].pImageInfo = ii3;
	wr[2].dstBinding = 24; wr[2].descriptorCount = 1;  wr[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; wr[2].pImageInfo = &ii24;
	wr[3].dstBinding = 49; wr[3].descriptorCount = 1;  wr[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; wr[3].pImageInfo = &iis;
	vkUpdateDescriptorSets(dev, 4, wr, 0, nullptr);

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

	auto upload = [&]() {
		for (int i = 0; i < 10; i++) std::memcpy(hbuf[i].map, s.b[i].data(), s.b[i].size() * 4);
		Begin();
		for (int i = 0; i < 10; i++) {
			VkBufferCopy c {0, 0, s.b[i].size() * 4};
			vkCmdCopyBuffer(cmd, hbuf[i].buf, dbuf[i].buf, 1, &c);
		}
		Barrier();
		Submit();
	};
	auto record = [&](int k) {
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipes[k]);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
		vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 128, pc);
		vkCmdDispatch(cmd, s.gx, s.gy, 1);
	};
	std::vector<uint32_t> out[2][10], bits[2][10];
	for (int k = 0; k < 2; k++) {
		for (int i = 6; i < 10; i++) std::memset(bitmap[i].map, 0, bitmap[i].size);
		upload();
		Begin();
		record(k);
		Barrier();
		for (int i = 6; i < 10; i++) {
			VkBufferCopy c {0, 0, s.b[i].size() * 4};
			vkCmdCopyBuffer(cmd, dbuf[i].buf, hbuf[i].buf, 1, &c);
		}
		Submit();
		for (int i = 6; i < 10; i++) {
			out[k][i].resize(s.b[i].size());
			std::memcpy(out[k][i].data(), hbuf[i].map, s.b[i].size() * 4);
			bits[k][i].resize(bitmap[i].size / 4);
			std::memcpy(bits[k][i].data(), bitmap[i].map, bitmap[i].size);
		}
	}
	// Dirty bit of dword `d` of buffer `i` (byte offset 256 * i, see the table above).
	const auto bit = [&](int k, int i, uint32_t d) {
		const uint32_t byte = 256u * i + d * 4;
		return (bits[k][i][byte >> 7] >> ((byte >> 2) & 31)) & 1u;
	};

	// ---- compare: per tile records are order-defined; mask slots come from a global atomic, so
	// they are compared by content (16 dwords) ----
	const uint32_t off7 = (s.pc[1] >> 24) & 255, off8 = s.pc[2] & 255, off9 = (s.pc[2] >> 8) & 255;
	const uint32_t maxLights = s.b[0][(s.pc[0] & 255) / 4 + 27];
	uint64_t       records = 0, masks = 0, full = 0, bad = 0, nonzero_bytes = 0, partial_bytes = 0;
	const uint32_t tiles = s.gx * s.gy;
	if (out[0][6][1] != out[1][6][1]) {
		std::printf("MISMATCH counter %u vs %u\n", out[0][6][1], out[1][6][1]);
		bad++;
	}
	for (uint32_t t = 0; t < tiles; t++) {
		const uint32_t ca = out[0][9][off9 / 4 + t], cbn = out[1][9][off9 / 4 + t];
		if (ca != cbn) {
			if (bad++ < 10) std::printf("MISMATCH tile %u count %08x vs %08x\n", t, ca, cbn);
			continue;
		}
		if (ca == 0xdeadbeefu) continue;
		for (uint32_t i = 0; i < ca && i < maxLights; i++) {
			const uint32_t ra = out[0][8][off8 / 4 + t * maxLights + i], rb = out[1][8][off8 / 4 + t * maxLights + i];
			records++;
			const uint32_t sa = ra & 0x3fffff, sb = rb & 0x3fffff;
			if ((ra >> 22) != (rb >> 22) || (sa == 0x3fffff) != (sb == 0x3fffff)) {
				if (bad++ < 10) std::printf("MISMATCH tile %u rec %u: %08x vs %08x\n", t, i, ra, rb);
				continue;
			}
			if (sa == 0x3fffff) {
				full++;
				continue;
			}
			masks++;
			for (uint32_t j = 0; j < 16; j++) {
				const uint32_t ma = out[0][7][(sa * 64 + off7) / 4 + j], mb = out[1][7][(sb * 64 + off7) / 4 + j];
				for (int byte = 0; byte < 4; byte++) {
					const uint32_t qa = (ma >> (8 * byte)) & 255;
					nonzero_bytes += qa != 0;
					partial_bytes += qa != 0 && qa != 255;
				}
				if (ma != mb) {
					if (bad++ < 10) std::printf("MISMATCH tile %u rec %u mask dword %u: %08x vs %08x\n", t, i, j, ma, mb);
				}
				if (bit(0, 7, (sa * 64 + off7) / 4 + j) != bit(1, 7, (sb * 64 + off7) / 4 + j)) {
					if (bad++ < 10) std::printf("MISMATCH dirty bit tile %u rec %u mask dword %u\n", t, i, j);
				}
			}
		}
	}
	// Dirty bitmaps: buffers 6, 8, 9 are written at order-defined places, so their bitmaps must be equal;
	// buffer 7's mask slots come from the atomic, so it is compared per record above and by count here.
	uint64_t dirty[2] = {0, 0};
	for (int i = 6; i < 10; i++) {
		for (int k = 0; k < 2; k++)
			for (uint32_t w: bits[k][i]) dirty[k] += std::popcount(w);
		if (i != 7 && bits[0][i] != bits[1][i]) {
			std::printf("MISMATCH dirty bitmap of buffer %d\n", i);
			bad++;
		}
	}
	if (dirty[0] != dirty[1]) {
		std::printf("MISMATCH dirty bits %llu vs %llu\n", (unsigned long long)dirty[0], (unsigned long long)dirty[1]);
		bad++;
	}
	std::printf("dirty bits A %llu B %llu\n", (unsigned long long)dirty[0], (unsigned long long)dirty[1]);
	std::printf("compare: %llu records (%llu masks, %llu fully lit), mask bytes nonzero %llu partial %llu, "
	            "counter %u, mismatches %llu\n",
	            (unsigned long long)records, (unsigned long long)masks, (unsigned long long)full,
	            (unsigned long long)nonzero_bytes, (unsigned long long)partial_bytes, out[0][6][1],
	            (unsigned long long)bad);

	// ---- timing: alternate A and B, each dispatch between timestamps, counter reset per run ----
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
			vkCmdFillBuffer(cmd, dbuf[6].buf, 0, VK_WHOLE_SIZE, 0);
			Barrier();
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
