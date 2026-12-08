// taabench: compares Kyty SPIR-V vs hand-written GLSL SPIR-V for UFC 6 37eda09a71af8251.
//   taabench <a.spv> <b.spv> [uReset=0|1] [runs]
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
#include <random>
#include <vector>

#define FN(x) static PFN_##x x;
#define VKFNS                                                                                                   \
	FN(vkCreateDevice) FN(vkEnumeratePhysicalDevices) FN(vkGetPhysicalDeviceProperties)                         \
	FN(vkGetPhysicalDeviceMemoryProperties) FN(vkGetDeviceQueue)                                                \
	FN(vkCreateBuffer) FN(vkGetBufferMemoryRequirements) FN(vkAllocateMemory) FN(vkBindBufferMemory)            \
	FN(vkMapMemory) FN(vkCreateImage) FN(vkGetImageMemoryRequirements) FN(vkBindImageMemory)                    \
	FN(vkCreateImageView) FN(vkCreateSampler) FN(vkCreateDescriptorSetLayout) FN(vkCreatePipelineLayout)        \
	FN(vkCreateShaderModule) FN(vkCreateComputePipelines) FN(vkCreateDescriptorPool)                            \
	FN(vkAllocateDescriptorSets) FN(vkUpdateDescriptorSets) FN(vkCreateCommandPool)                            \
	FN(vkAllocateCommandBuffers) FN(vkBeginCommandBuffer) FN(vkEndCommandBuffer) FN(vkQueueSubmit)              \
	FN(vkQueueWaitIdle) FN(vkCmdBindPipeline) FN(vkCmdBindDescriptorSets) FN(vkCmdPushConstants)                \
	FN(vkCmdDispatch) FN(vkCmdPipelineBarrier) FN(vkCmdCopyBufferToImage) FN(vkCmdCopyImageToBuffer)            \
	FN(vkCmdClearColorImage) FN(vkCreateQueryPool) FN(vkCmdResetQueryPool) FN(vkCmdWriteTimestamp)              \
	FN(vkGetQueryPoolResults) FN(vkResetCommandBuffer)                                                          \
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
static Buf MakeBuf(size_t size, VkBufferUsageFlags usage, bool host) {
	Buf                b {};
	VkBufferCreateInfo ci {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	ci.size  = size;
	ci.usage = usage;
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

struct Img {
	VkImage     img;
	VkImageView view;
};
static Img MakeImage(uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage, VkImageLayout final_layout,
                     const void* data, size_t bytes) {
	Img               im {};
	VkImageCreateInfo ci {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	ci.imageType   = VK_IMAGE_TYPE_2D;
	ci.format      = fmt;
	ci.extent      = {w, h, 1};
	ci.mipLevels   = 1;
	ci.arrayLayers = 1;
	ci.samples     = VK_SAMPLE_COUNT_1_BIT;
	ci.tiling      = VK_IMAGE_TILING_OPTIMAL;
	ci.usage       = usage;
	CHECK(vkCreateImage(dev, &ci, nullptr, &im.img));
	VkMemoryRequirements mr;
	vkGetImageMemoryRequirements(dev, im.img, &mr);
	VkMemoryAllocateInfo ai {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	ai.allocationSize  = mr.size;
	ai.memoryTypeIndex = MemType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	VkDeviceMemory mem;
	CHECK(vkAllocateMemory(dev, &ai, nullptr, &mem));
	CHECK(vkBindImageMemory(dev, im.img, mem, 0));
	Buf staging {};
	if (data != nullptr) {
		staging = MakeBuf(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
		std::memcpy(staging.map, data, bytes);
	}
	Begin();
	VkImageMemoryBarrier ib {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	ib.image               = im.img;
	ib.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	if (data != nullptr) {
		ib.oldLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
		ib.newLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
		                     nullptr, 1, &ib);
		VkBufferImageCopy region {};
		region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		region.imageExtent      = {w, h, 1};
		vkCmdCopyBufferToImage(cmd, staging.buf, im.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
		ib.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	} else {
		ib.oldLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
		ib.srcAccessMask = 0;
	}
	ib.newLayout     = final_layout;
	ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
	                     nullptr, 1, &ib);
	Submit();
	VkImageViewCreateInfo vi {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	vi.image            = im.img;
	vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
	vi.format           = fmt;
	vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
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

static uint16_t FloatToF16(float f) {
	uint32_t x;
	std::memcpy(&x, &f, 4);
	uint32_t sign = (x >> 16) & 0x8000u;
	int32_t  exp  = int32_t((x >> 23) & 0xffu) - 127 + 15;
	uint32_t mant = x & 0x7fffffu;
	if (exp <= 0) return uint16_t(sign);
	if (exp >= 31) return uint16_t(sign | 0x7c00u);
	return uint16_t(sign | (uint32_t(exp) << 10) | (mant >> 13));
}
static float F16ToFloat(uint16_t h) {
	uint32_t sign = uint32_t(h & 0x8000u) << 16;
	uint32_t exp  = (h >> 10) & 0x1fu;
	uint32_t mant = h & 0x3ffu;
	uint32_t f;
	if (exp == 0) {
		if (mant == 0) f = sign;
		else {
			exp = 127 - 14;
			while ((mant & 0x400u) == 0) { mant <<= 1; exp--; }
			mant &= 0x3ffu;
			f = sign | (exp << 23) | (mant << 13);
		}
	} else if (exp == 31) {
		f = sign | 0x7f800000u | (mant << 13);
	} else {
		f = sign | ((exp + 127 - 15) << 23) | (mant << 13);
	}
	float r;
	std::memcpy(&r, &f, 4);
	return r;
}
static uint32_t U(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

int main(int argc, char** argv) {
	if (argc < 3) {
		std::fprintf(stderr, "taabench a.spv b.spv [uReset=0] [runs=9]\n");
		return 1;
	}
	const uint32_t uReset = argc > 3 ? uint32_t(std::atoi(argv[3])) : 0u;
	const int      runs   = argc > 4 ? std::atoi(argv[4]) : 9;
	HMODULE        lib    = LoadLibraryA("vulkan-1.dll");
	gipa                  = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");
	pvkCreateInstance     = (PFN_vkCreateInstance)gipa(nullptr, "vkCreateInstance");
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
	std::printf("device %s uReset=%u\n", props.deviceName, uReset);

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
	f12.pNext                  = &f13;
	f12.shaderFloat16          = VK_TRUE;
	f12.scalarBlockLayout      = VK_TRUE;
	f12.uniformAndStorageBuffer8BitAccess = VK_TRUE;
	VkPhysicalDeviceVulkan11Features f11 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
	f11.pNext                              = &f12;
	f11.storageBuffer16BitAccess           = VK_TRUE;
	f11.uniformAndStorageBuffer16BitAccess = VK_TRUE;
	VkPhysicalDeviceFeatures2 f2 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
	f2.features.robustBufferAccess                   = VK_TRUE;
	f2.features.shaderInt16                          = VK_TRUE;
	f2.features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
	f2.pNext                                         = &f11;
	float                   prio = 1.0f;
	VkDeviceQueueCreateInfo qci {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
	qci.queueCount       = 1;
	qci.pQueuePriorities = &prio;
	const char* exts[]   = {VK_EXT_ROBUSTNESS_2_EXTENSION_NAME, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME};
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

	const uint32_t W = 2560, H = 1440;
	const uint32_t GX = W / 8, GY = H / 8;

	std::vector<uint32_t> cb(16384, 0);
	const uint32_t offBytes = 32u;
	const uint32_t cbBase   = offBytes >> 2u;
	cb[cbBase + 4]  = W;
	cb[cbBase + 5]  = H;
	cb[cbBase + 12] = U(float(W));
	cb[cbBase + 13] = U(float(H));
	cb[cbBase + 18] = U(float(W));
	cb[cbBase + 19] = U(float(H));
	cb[cbBase + 20] = U(1.0f / W);
	cb[cbBase + 21] = U(1.0f / H);
	cb[cbBase + 24] = U(1.0f / W);
	cb[cbBase + 25] = U(1.0f / H);
	cb[cbBase + 28] = U(0.25f);
	cb[cbBase + 29] = U(-0.35f);
	cb[cbBase + 34] = U(1.0f);
	cb[cbBase + 35] = U(1.0f);
	cb[cbBase + 37] = U(1.0f);
	cb[cbBase + 39] = uReset;
	Buf ubo = MakeBuf(cb.size() * 4, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
	std::memcpy(ubo.map, cb.data(), cb.size() * 4);
	uint32_t pc[32] {};
	pc[0] = offBytes;

	std::mt19937 rng(777);
	std::uniform_real_distribution<float> u01(0.0f, 1.0f), umv(-0.02f, 0.02f);
	const size_t N = size_t(W) * H;
	std::vector<uint16_t> pxReact(N * 4), pxMv(N * 4), pxHist(N * 4), pxCurr(N * 4), pxInstab(N * 4);
	for (size_t i = 0; i < N; i++) {
		pxReact[i*4+0] = FloatToF16(u01(rng) * 0.4f);
		pxReact[i*4+1] = FloatToF16(u01(rng) * 0.2f);
		pxMv[i*4+0]    = FloatToF16((i % 29 == 0) ? 2.0f : umv(rng)); // some out-of-bounds MVs too
		pxMv[i*4+1]    = FloatToF16(umv(rng));
		pxHist[i*4+0]  = FloatToF16(u01(rng));
		pxHist[i*4+1]  = FloatToF16(0.35f + 0.3f * u01(rng));
		pxHist[i*4+2]  = FloatToF16(0.35f + 0.3f * u01(rng));
		pxHist[i*4+3]  = FloatToF16(0.8f * u01(rng));
		pxCurr[i*4+0]  = FloatToF16(u01(rng));
		pxCurr[i*4+1]  = FloatToF16(0.35f + 0.3f * u01(rng));
		pxCurr[i*4+2]  = FloatToF16(0.35f + 0.3f * u01(rng));
		pxCurr[i*4+3]  = FloatToF16(1.0f);
		pxInstab[i*4+0] = FloatToF16(u01(rng));
	}
	std::vector<uint16_t> pxLut(64 * 4);
	for (size_t i = 0; i < 64; i++) {
		pxLut[i*4+0] = FloatToF16(-0.05f);
		pxLut[i*4+1] = FloatToF16(0.55f);
		pxLut[i*4+2] = FloatToF16(0.55f);
		pxLut[i*4+3] = FloatToF16(-0.05f);
	}

	Img im0 = MakeImage(W, H, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, pxReact.data(), pxReact.size() * 2);
	Img im1 = MakeImage(W, H, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, pxMv.data(), pxMv.size() * 2);
	Img im2 = MakeImage(W, H, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, pxHist.data(), pxHist.size() * 2);
	Img im3 = MakeImage(64, 1, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, pxLut.data(), pxLut.size() * 2);
	Img im4 = MakeImage(W, H, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, pxCurr.data(), pxCurr.size() * 2);
	Img im5 = MakeImage(W, H, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, pxInstab.data(), pxInstab.size() * 2);
	Img imOut = MakeImage(W, H, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_LAYOUT_GENERAL, nullptr, 0);
	Buf readback = MakeBuf(N * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);

	VkSampler samps[3];
	for (int i = 0; i < 3; i++) {
		VkSamplerCreateInfo sci {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
		sci.magFilter = sci.minFilter = (i == 1 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
		sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		CHECK(vkCreateSampler(dev, &sci, nullptr, &samps[i]));
	}

	VkDescriptorSetLayoutBinding lb[5] {};
	lb[0] = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[1] = {3, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 6, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[2] = {31, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[3] = {49, VK_DESCRIPTOR_TYPE_SAMPLER, 3, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	lb[4] = {56, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
	VkDescriptorSetLayoutCreateInfo dl {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	dl.bindingCount = 5;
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
	VkDescriptorPoolSize ps[5] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1},
	                              {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 6},
	                              {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1},
	                              {VK_DESCRIPTOR_TYPE_SAMPLER, 3},
	                              {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}};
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
	VkDescriptorBufferInfo bi_sb {ubo.buf, 0, VK_WHOLE_SIZE};
	VkDescriptorBufferInfo bi_ub {ubo.buf, 0, VK_WHOLE_SIZE};
	VkDescriptorImageInfo  ii3[6] = {
	    {VK_NULL_HANDLE, im0.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
	    {VK_NULL_HANDLE, im1.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
	    {VK_NULL_HANDLE, im2.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
	    {VK_NULL_HANDLE, im3.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
	    {VK_NULL_HANDLE, im4.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
	    {VK_NULL_HANDLE, im5.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
	};
	VkDescriptorImageInfo ii31   = {VK_NULL_HANDLE, imOut.view, VK_IMAGE_LAYOUT_GENERAL};
	VkDescriptorImageInfo iis[3] = {
	    {samps[0], VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
	    {samps[1], VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
	    {samps[2], VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
	};
	VkWriteDescriptorSet wr[5] {};
	for (auto& w: wr) { w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w.dstSet = ds; }
	wr[0].dstBinding = 0;  wr[0].descriptorCount = 1; wr[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; wr[0].pBufferInfo = &bi_sb;
	wr[1].dstBinding = 3;  wr[1].descriptorCount = 6; wr[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;  wr[1].pImageInfo = ii3;
	wr[2].dstBinding = 31; wr[2].descriptorCount = 1; wr[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;  wr[2].pImageInfo = &ii31;
	wr[3].dstBinding = 49; wr[3].descriptorCount = 3; wr[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;        wr[3].pImageInfo = iis;
	wr[4].dstBinding = 56; wr[4].descriptorCount = 1; wr[4].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; wr[4].pBufferInfo = &bi_ub;
	vkUpdateDescriptorSets(dev, 5, wr, 0, nullptr);

	VkPipeline pipes[2];
	for (int k = 0; k < 2; k++) {
		auto code = ReadSpv(argv[1 + k]);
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

	std::vector<uint16_t> out[2];
	for (int k = 0; k < 2; k++) {
		Begin();
		VkClearColorValue cv {};
		VkImageSubresourceRange rng_all {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		vkCmdClearColorImage(cmd, imOut.img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rng_all);
		Barrier();
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipes[k]);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
		vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 128, pc);
		vkCmdDispatch(cmd, GX, GY, 1);
		Barrier();
		VkBufferImageCopy reg {};
		reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		reg.imageExtent      = {W, H, 1};
		vkCmdCopyImageToBuffer(cmd, imOut.img, VK_IMAGE_LAYOUT_GENERAL, readback.buf, 1, &reg);
		Submit();
		out[k].resize(N * 4);
		std::memcpy(out[k].data(), readback.map, out[k].size() * 2);
	}

	uint64_t exact_bad = 0, tol_bad = 0, tol_ch[4] = {}, tol_bk[4] = {};
	double max_err = 0.0;
	for (size_t i = 0; i < N; i++) {
		for (int c = 0; c < 4; c++) {
			uint16_t a = out[0][i * 4 + c], b = out[1][i * 4 + c];
			if (a != b) {
				exact_bad++;
				double err = std::fabs(double(F16ToFloat(a)) - double(F16ToFloat(b)));
				if (err > max_err) max_err = err;
				if (err > 2e-3 || std::isnan(err)) {
					tol_ch[c]++;
					tol_bk[std::isnan(err) ? 3 : err > 3e-2 ? 3 : err > 1e-2 ? 2 : err > 5e-3 ? 1 : 0]++;
					if (tol_bad++ < 40) {
						std::printf("MISMATCH (%zu,%zu) ch%d: 0x%04x (%.6g) vs 0x%04x (%.6g) | A", i % W, i / W, c,
						            a, F16ToFloat(a), b, F16ToFloat(b));
						for (int q = 0; q < 4; q++) std::printf(" %.6g", F16ToFloat(out[0][i * 4 + q]));
						std::printf(" | B");
						for (int q = 0; q < 4; q++) std::printf(" %.6g", F16ToFloat(out[1][i * 4 + q]));
						std::printf("\n");
					}
				}
			}
		}
	}
	std::printf("tol by channel %llu %llu %llu %llu | by err (2e-3..5e-3, ..1e-2, ..3e-2, more/nan) %llu %llu %llu %llu\n",
	            (unsigned long long)tol_ch[0], (unsigned long long)tol_ch[1], (unsigned long long)tol_ch[2], (unsigned long long)tol_ch[3],
	            (unsigned long long)tol_bk[0], (unsigned long long)tol_bk[1], (unsigned long long)tol_bk[2], (unsigned long long)tol_bk[3]);
	std::printf("compare: %u x %u px, exact_mismatches=%llu, tol_mismatches(>2e-3)=%llu, max_err=%.6g\n",
	            W, H, (unsigned long long)exact_bad, (unsigned long long)tol_bad, max_err);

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
			Barrier();
			vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 2 * k);
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipes[k]);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
			vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 128, pc);
			vkCmdDispatch(cmd, GX, GY, 1);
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
	return tol_bad != 0 ? 2 : 0;
}
