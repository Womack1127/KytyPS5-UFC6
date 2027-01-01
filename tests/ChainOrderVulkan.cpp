// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The same engine code as ChainOrderTests.cpp (chainOrder/engine.h) records into real Vulkan command buffers here, with
// real draws, dispatches and descriptors, and the Khronos validation layer looks for missing barriers (synchronization
// validation). Each sequence of packets is recorded with the barriers of KYTY_CHAIN_FLUSH_ORDER=0 and =1. Needs the layer
// and a Vulkan driver; Mesa's software driver will do. Exit code 0: hazards with the old barriers in the sequences that
// have the fault and in no other, none at all with the new ones.
//
//   chain_order_vulkan [--show] [sequence ...]     (packets: see `What` below; --show prints what is recorded)
#include "chainOrder/engine.h"

#include "draw_frag.h"
#include "draw_vert.h"
#include "convert_comp.h"
#include "gds_comp.h"
#include "image_comp.h"
#include "none_comp.h"
#include "write_comp.h"

#include <set>
#include <dlfcn.h>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace {

using namespace Libs::Graphics;

constexpr uint64_t GuestB = 0x100000, GuestArguments = 0x700000, Size = 4096;
constexpr auto     Format = vk::Format::eR8G8B8A8Unorm;

std::set<std::string> g_hazards; // The distinct messages since the last clear ...
size_t                g_hazard_count = 0, g_other_count = 0;
bool                  g_show = false;

VKAPI_ATTR VkBool32 VKAPI_CALL Message(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                       const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
	const std::string id = data->pMessageIdName != nullptr ? data->pMessageIdName : "";
	if (id.starts_with("SYNC-HAZARD")) {
		g_hazard_count++;
		std::string text = data->pMessage;
		if (const auto at = text.find("| vk"); at != std::string::npos) text = text.substr(at + 2);
		g_hazards.insert(id + ": " + text);
	} else {
		g_other_count++;
		std::printf("validation: %s\n", data->pMessage);
	}
	return VK_FALSE;
}

template <class T>
T Must(vk::ResultValue<T> result, const char* what) {
	if (result.result != vk::Result::eSuccess) {
		std::printf("%s: %s\n", what, vk::to_string(result.result).c_str());
		std::exit(2);
	}
	return std::move(result.value);
}
void Must(vk::Result result, const char* what) {
	if (result != vk::Result::eSuccess) {
		std::printf("%s: %s\n", what, vk::to_string(result).c_str());
		std::exit(2);
	}
}

struct Card {
	vk::Instance            instance;
	vk::PhysicalDevice      physical;
	vk::Device              device;
	vk::Queue               queue;
	uint32_t                family = 0;
	vk::CommandPool         pool;
	vk::DescriptorSetLayout set_layout;
	vk::PipelineLayout      layout;
	vk::DescriptorSet       set, convert_sets[8];
	vk::DescriptorPool      descriptors;
	vk::Buffer              b, arguments, records, gds;
	vk::Image               image, target;
	vk::ImageView           image_view, target_view;
	vk::Sampler             sampler;
	vk::Pipeline            draw, none, write, storage_image, global, convert;

	uint32_t Memory(uint32_t bits, vk::MemoryPropertyFlags flags) {
		const auto p = physical.getMemoryProperties();
		for (uint32_t i = 0; i < p.memoryTypeCount; i++) {
			if (((bits >> i) & 1u) != 0 && (p.memoryTypes[i].propertyFlags & flags) == flags) return i;
		}
		std::exit(2);
	}
	vk::Buffer MakeBuffer(vk::BufferUsageFlags usage, uint32_t value) {
		vk::BufferCreateInfo info {};
		info.size         = Size;
		info.usage        = usage;
		const auto buffer = Must(device.createBuffer(info), "buffer");
		const auto needs  = device.getBufferMemoryRequirements(buffer);
		vk::MemoryAllocateInfo allocate {};
		allocate.allocationSize  = needs.size;
		allocate.memoryTypeIndex = Memory(needs.memoryTypeBits, vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);
		const auto memory = Must(device.allocateMemory(allocate), "memory");
		Must(device.bindBufferMemory(buffer, memory, 0), "bind");
		auto* words = static_cast<uint32_t*>(Must(device.mapMemory(memory, 0, VK_WHOLE_SIZE), "map"));
		std::fill_n(words, Size / 4, value);
		device.unmapMemory(memory);
		return buffer;
	}
	std::pair<vk::Image, vk::ImageView> MakeImage(vk::ImageUsageFlags usage) {
		vk::ImageCreateInfo info {};
		info.imageType   = vk::ImageType::e2D;
		info.format      = Format;
		info.extent      = vk::Extent3D {16, 16, 1};
		info.mipLevels   = info.arrayLayers = 1;
		info.usage       = usage;
		const auto made  = Must(device.createImage(info), "image");
		const auto needs = device.getImageMemoryRequirements(made);
		vk::MemoryAllocateInfo allocate {};
		allocate.allocationSize  = needs.size;
		allocate.memoryTypeIndex = Memory(needs.memoryTypeBits, {});
		Must(device.bindImageMemory(made, Must(device.allocateMemory(allocate), "memory"), 0), "bind");
		vk::ImageViewCreateInfo view {};
		view.image            = made;
		view.viewType         = vk::ImageViewType::e2D;
		view.format           = Format;
		view.subresourceRange = vk::ImageSubresourceRange {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		return {made, Must(device.createImageView(view), "view")};
	}
	template <size_t Count>
	vk::PipelineShaderStageCreateInfo Shader(vk::ShaderStageFlagBits stage, const uint32_t (&code)[Count]) {
		vk::ShaderModuleCreateInfo info {};
		info.codeSize = sizeof(code);
		info.pCode    = code;
		vk::PipelineShaderStageCreateInfo result {};
		result.stage  = stage;
		result.module = Must(device.createShaderModule(info), "shader");
		result.pName  = "main";
		return result;
	}
	template <size_t Count>
	vk::Pipeline Compute(const uint32_t (&code)[Count]) {
		vk::ComputePipelineCreateInfo info {};
		info.stage  = Shader(vk::ShaderStageFlagBits::eCompute, code);
		info.layout = layout;
		return Must(device.createComputePipeline({}, info), "compute pipeline");
	}
	void MakeDraw() {
		const vk::PipelineShaderStageCreateInfo stages[] {Shader(vk::ShaderStageFlagBits::eVertex, draw_vert_spv),
		                                                  Shader(vk::ShaderStageFlagBits::eFragment, draw_frag_spv)};
		const vk::VertexInputBindingDescription   binding {0, 16, vk::VertexInputRate::eVertex};
		const vk::VertexInputAttributeDescription attribute {0, 0, vk::Format::eR32G32B32A32Sfloat, 0};
		vk::PipelineVertexInputStateCreateInfo    input {};
		input.vertexBindingDescriptionCount = input.vertexAttributeDescriptionCount = 1;
		input.pVertexBindingDescriptions   = &binding;
		input.pVertexAttributeDescriptions = &attribute;
		vk::PipelineInputAssemblyStateCreateInfo assembly {};
		assembly.topology = vk::PrimitiveTopology::eTriangleList;
		const vk::Viewport viewport {0, 0, 16, 16, 0, 1};
		const vk::Rect2D   scissor {{0, 0}, {16, 16}};
		vk::PipelineViewportStateCreateInfo view {};
		view.viewportCount = view.scissorCount = 1;
		view.pViewports = &viewport;
		view.pScissors  = &scissor;
		vk::PipelineRasterizationStateCreateInfo raster {};
		raster.lineWidth = 1.0f;
		vk::PipelineMultisampleStateCreateInfo samples {};
		samples.rasterizationSamples = vk::SampleCountFlagBits::e1;
		vk::PipelineColorBlendAttachmentState blend {};
		blend.colorWriteMask = vk::ColorComponentFlagBits::eR;
		vk::PipelineColorBlendStateCreateInfo blends {};
		blends.attachmentCount = 1;
		blends.pAttachments    = &blend;
		vk::PipelineRenderingCreateInfo rendering {};
		rendering.colorAttachmentCount    = 1;
		rendering.pColorAttachmentFormats = &Format;
		vk::GraphicsPipelineCreateInfo info {};
		info.pNext               = &rendering;
		info.stageCount          = 2;
		info.pStages             = stages;
		info.pVertexInputState   = &input;
		info.pInputAssemblyState = &assembly;
		info.pViewportState      = &view;
		info.pRasterizationState = &raster;
		info.pMultisampleState   = &samples;
		info.pColorBlendState    = &blends;
		info.layout              = layout;
		draw                     = Must(device.createGraphicsPipeline({}, info), "graphics pipeline");
	}
	void Open() {
		void* library = dlopen("libvulkan.so.1", RTLD_NOW);
		if (library == nullptr) std::exit(2);
		VULKAN_HPP_DEFAULT_DISPATCHER.init(reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr")));
		vk::ApplicationInfo app {};
		app.apiVersion = VK_API_VERSION_1_3;
		const char* layers[] {"VK_LAYER_KHRONOS_validation"};
		const char* extensions[] {VK_EXT_DEBUG_UTILS_EXTENSION_NAME, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME};
		const auto  enable = vk::ValidationFeatureEnableEXT::eSynchronizationValidation;
		vk::ValidationFeaturesEXT features {};
		features.enabledValidationFeatureCount = 1;
		features.pEnabledValidationFeatures    = &enable;
		vk::DebugUtilsMessengerCreateInfoEXT messages {};
		messages.pNext           = &features;
		messages.messageSeverity = vk::DebugUtilsMessageSeverityFlagBitsEXT::eError | vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning;
		messages.messageType     = vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation;
		messages.pfnUserCallback = reinterpret_cast<decltype(messages.pfnUserCallback)>(&Message);
		vk::InstanceCreateInfo info {};
		info.pNext                   = &messages;
		info.pApplicationInfo        = &app;
		info.enabledLayerCount       = 1;
		info.ppEnabledLayerNames     = layers;
		info.enabledExtensionCount   = 2;
		info.ppEnabledExtensionNames = extensions;
		instance                     = Must(vk::createInstance(info), "instance with the validation layer");
		VULKAN_HPP_DEFAULT_DISPATCHER.init(instance);
		messages.pNext = nullptr;
		(void)Must(instance.createDebugUtilsMessengerEXT(messages), "messenger");
		physical            = Must(instance.enumeratePhysicalDevices(), "devices").at(0);
		const auto families = physical.getQueueFamilyProperties();
		while (!(families.at(family).queueFlags & vk::QueueFlagBits::eGraphics) || !(families[family].queueFlags & vk::QueueFlagBits::eCompute)) family++;
		const float               priority = 1.0f;
		vk::DeviceQueueCreateInfo queues {};
		queues.queueFamilyIndex = family;
		queues.queueCount       = 1;
		queues.pQueuePriorities = &priority;
		vk::PhysicalDeviceVulkan13Features v13 {};
		v13.dynamicRendering = v13.synchronization2 = VK_TRUE;
		vk::DeviceCreateInfo create {};
		create.pNext                = &v13;
		create.queueCreateInfoCount = 1;
		create.pQueueCreateInfos    = &queues;
		device                      = Must(physical.createDevice(create), "device");
		VULKAN_HPP_DEFAULT_DISPATCHER.init(device);
		queue = device.getQueue(family, 0);
		vk::CommandPoolCreateInfo pools {};
		pools.queueFamilyIndex = family;
		pool                   = Must(device.createCommandPool(pools), "command pool");
	}
	void Fill() {
		using Type = vk::DescriptorType;
		const auto all = vk::ShaderStageFlagBits::eCompute | vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment;
		const Type types[] {Type::eStorageBuffer, Type::eCombinedImageSampler, Type::eStorageImage, Type::eStorageBuffer, Type::eStorageBuffer, Type::eStorageBuffer};
		std::vector<vk::DescriptorSetLayoutBinding> bindings;
		for (uint32_t i = 0; i < 6; i++) bindings.push_back(vk::DescriptorSetLayoutBinding {i, types[i], 1, all, nullptr});
		vk::DescriptorSetLayoutCreateInfo sets {};
		sets.setBindings(bindings);
		set_layout = Must(device.createDescriptorSetLayout(sets), "set layout");
		vk::PipelineLayoutCreateInfo pipeline {};
		pipeline.setSetLayouts(set_layout);
		layout = Must(device.createPipelineLayout(pipeline), "pipeline layout");
		const vk::DescriptorPoolSize sizes[] {{Type::eStorageBuffer, 64}, {Type::eCombinedImageSampler, 16}, {Type::eStorageImage, 16}};
		vk::DescriptorPoolCreateInfo pools {};
		pools.maxSets = 16;
		pools.setPoolSizes(sizes);
		descriptors = Must(device.createDescriptorPool(pools), "descriptor pool");

		const auto storage = vk::BufferUsageFlagBits::eStorageBuffer;
		b                  = MakeBuffer(storage | vk::BufferUsageFlagBits::eVertexBuffer, 0);
		arguments          = MakeBuffer(storage | vk::BufferUsageFlagBits::eIndirectBuffer, 1);
		records            = MakeBuffer(storage | vk::BufferUsageFlagBits::eIndirectBuffer, 1);
		gds                = MakeBuffer(storage, 0);
		std::tie(image, image_view)   = MakeImage(vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage);
		std::tie(target, target_view) = MakeImage(vk::ImageUsageFlagBits::eColorAttachment);
		sampler                       = Must(device.createSampler({}), "sampler");
		for (uint32_t i = 0; i < 9; i++) { // One for the game's shaders, one for each packet's thread-count pass.
			vk::DescriptorSetAllocateInfo allocate {};
			allocate.descriptorPool = descriptors;
			allocate.setSetLayouts(set_layout);
			const auto                     made = Must(device.allocateDescriptorSets(allocate), "set").at(0);
			const vk::DescriptorBufferInfo buffers[] {{b, 0, Size}, {gds, 0, Size}, {arguments, 0, 12}, {records, i == 0 ? 0u : (i - 1) * 64u, 12}};
			const vk::DescriptorImageInfo  sampled {sampler, image_view, vk::ImageLayout::eGeneral}, stored {{}, image_view, vk::ImageLayout::eGeneral};
			std::vector<vk::WriteDescriptorSet> writes;
			for (const auto& [slot, info]: {std::pair {0u, 0}, {3u, 1}, {4u, 2}, {5u, 3}}) {
				vk::WriteDescriptorSet w {};
				w.dstSet = made, w.dstBinding = slot, w.descriptorCount = 1, w.descriptorType = Type::eStorageBuffer, w.pBufferInfo = &buffers[info];
				writes.push_back(w);
			}
			vk::WriteDescriptorSet w {};
			w.dstSet = made, w.dstBinding = 1, w.descriptorCount = 1, w.descriptorType = Type::eCombinedImageSampler, w.pImageInfo = &sampled;
			writes.push_back(w);
			w.dstBinding = 2, w.descriptorType = Type::eStorageImage, w.pImageInfo = &stored;
			writes.push_back(w);
			device.updateDescriptorSets(writes, {});
			(i == 0 ? set : convert_sets[i - 1]) = made;
		}
		MakeDraw();
		none          = Compute(none_comp_spv);
		write         = Compute(write_comp_spv);
		storage_image = Compute(image_comp_spv);
		global        = Compute(gds_comp_spv);
		convert       = Compute(convert_comp_spv);
	}
	vk::CommandBuffer NewBuffer() {
		vk::CommandBufferAllocateInfo info {};
		info.commandPool        = pool;
		info.commandBufferCount = 1;
		return Must(device.allocateCommandBuffers(info), "command buffer").at(0);
	}
	void Submit(vk::CommandBuffer command, bool wait) {
		vk::SubmitInfo info {};
		info.setCommandBuffers(command);
		Must(queue.submit(info), "submit");
		if (wait) Must(device.waitIdle(), "wait");
	}
	void Prepare() { // Both images into the layouts they keep, and everything before a sequence is over.
		const auto                 command = NewBuffer();
		vk::CommandBufferBeginInfo begin {};
		Must(command.begin(begin), "begin");
		std::vector<vk::ImageMemoryBarrier> barriers;
		for (const auto& [which, to]: {std::pair {image, vk::ImageLayout::eGeneral}, {target, vk::ImageLayout::eColorAttachmentOptimal}}) {
			vk::ImageMemoryBarrier barrier {};
			barrier.dstAccessMask       = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite;
			barrier.newLayout           = to;
			barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.image               = which;
			barrier.subresourceRange    = vk::ImageSubresourceRange {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
			barriers.push_back(barrier);
		}
		command.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eAllCommands, {}, nullptr, nullptr, barriers);
		Must(command.end(), "end");
		Submit(command, true);
	}
};

struct CardHost final: Host {
	Card&       card;
	std::string sequence;
	explicit CardHost(Card& c, std::string s): card(c), sequence(std::move(s)) {}
	void Show(const char* what, uint32_t packet) {
		if (g_show) std::printf("      %s (%c%u)\n", what, sequence[packet], packet);
	}
	vk::CommandBuffer NewCommandBuffer() override { return card.NewBuffer(); }
	void              Submit(vk::CommandBuffer command) override { card.Submit(command, false); }
	void              BeginPass(vk::CommandBuffer command) override {
        vk::RenderingAttachmentInfo color {};
		color.imageView   = card.target_view;
		color.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
		color.loadOp      = vk::AttachmentLoadOp::eDontCare;
		color.storeOp     = vk::AttachmentStoreOp::eDontCare;
		vk::RenderingInfo info {};
		info.renderArea = vk::Rect2D {{0, 0}, {16, 16}};
		info.layerCount = 1;
		info.setColorAttachments(color);
		// The render target of an earlier pass is not this program's question.
		vk::MemoryBarrier target {};
		target.srcAccessMask = target.dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite;
		command.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput, vk::PipelineStageFlagBits::eColorAttachmentOutput, {}, target, nullptr, nullptr);
		command.beginRendering(info);
	}
	void Draw(vk::CommandBuffer command, uint32_t packet) override {
		Show("draw", packet);
		command.bindPipeline(vk::PipelineBindPoint::eGraphics, card.draw);
		command.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, card.layout, 0, card.set, nullptr);
		command.bindVertexBuffers(0, card.b, vk::DeviceSize {0});
		command.draw(3, 1, 0, 0);
	}
	void Bind(vk::CommandBuffer command, uint32_t packet) override {
		Show("dispatch, or its descriptors", packet);
		command.bindDescriptorSets(vk::PipelineBindPoint::eCompute, card.layout, 0, card.set, nullptr);
	}
	void Convert(vk::CommandBuffer command, uint32_t packet) override {
		Show("thread-count pass", packet);
		command.bindPipeline(vk::PipelineBindPoint::eCompute, card.convert);
		command.bindDescriptorSets(vk::PipelineBindPoint::eCompute, card.layout, 0, card.convert_sets[packet], nullptr);
		command.dispatch(1, 1, 1);
	}
	void Barrier(const char* name) override {
		if (g_show) std::printf("      barrier \"%s\"\n", name);
	}
	vk::Buffer   Records() override { return card.records; }
	vk::Buffer   Arguments() override { return card.arguments; }
	vk::Buffer   GlobalDataShare() override { return card.gds; }
	vk::Pipeline Pipeline(uint32_t packet) override {
		switch (sequence[packet]) {
			case 'w':
			case 'x':
			case 'T': return card.write;
			case 'M': return card.storage_image;
			case 'g': return card.global;
			default: return card.none;
		}
	}
};

Dispatch What(char packet) {
	Dispatch d;
	d.arguments = GuestArguments;
	switch (packet) {
		case 'r': break;                                      // writes nothing
		case 'i': d.indirect = true; break;                   // the same, group counts from a buffer
		case 't': d.indirect = d.thread_counts = true; break; // the same, counts in threads
		case 'g': d.gds = true; break;                        // writes only the global data share
		case 'w': d.buffers = {{GuestB, Size, true}}; break;  // writes the buffer the draw reads
		case 'x': d.buffers = {{GuestB, Size, true}}; d.indirect = true; break;
		case 'T': d.buffers = {{GuestB, Size, true}}; d.indirect = d.thread_counts = true; break;
		case 'M': d.writes_image = true; break;               // writes the image the draw samples
		default: std::printf("no packet %c\n", packet); std::exit(2);
	}
	return d;
}

size_t Record(Card& card, const std::string& sequence, bool order, bool fence) {
	g_flush_order = order;
	g_tc_fence    = fence;
	card.Prepare();
	g_hazards.clear();
	g_hazard_count = 0;
	CardHost host(card, sequence);
	Engine   engine(host);
	engine.m_image = card.image;
	for (uint32_t i = 0; i < sequence.size(); i++) {
		switch (sequence[i]) {
			case 'G': engine.Draw(i); break;
			case 'F': engine.Flush(0x07); break; // CS partial flush
			case 'P': engine.Flush(0x10); break; // PS partial flush
			case 'E': engine.Wait(); break;      // WAIT_REG_MEM, ACQUIRE_MEM, end-of-pipe events
			default: engine.Run(What(sequence[i]), i);
		}
	}
	engine.Submit(false);
	Must(card.device.waitIdle(), "wait");
	return g_hazard_count;
}

} // namespace

int main(int argc, char** argv) {
	std::vector<std::pair<std::string, bool>> sequences; // Has it the fault with the old barriers?
	bool                                      judge = true;
	for (int i = 1; i < argc; i++) {
		if (std::strcmp(argv[i], "--show") == 0) {
			g_show = true;
		} else {
			sequences.emplace_back(argv[i], false);
			judge = false;
		}
	}
	if (sequences.empty()) {
		sequences = {{"GPrw", true},  {"GFrw", true},  {"GErw", true},  {"GPrM", true},   {"GrFrw", true}, {"GPrrw", true},
		             {"GPrwFw", true}, {"GPw", false},  {"GPiw", false}, {"GPtw", false},  {"GPgw", false}, {"GrPw", false},
		             {"GPrx", false}, {"GPrT", false}, {"GPT", false},  {"GPtFw", false}, {"GPTFT", false}, {"GPtFTFw", false}};
	}
	Card card;
	card.Open();
	card.Fill();
	std::printf("device: %s\n", card.physical.getProperties().deviceName.data());
	std::printf("%-10s %22s %22s %30s\n", "sequence", "FLUSH_ORDER=0", "FLUSH_ORDER=1", "=1 and THREADCOUNT_FENCE=1");
	bool good = true;
	for (const auto& [sequence, faulty]: sequences) {
		size_t                counts[3] {};
		std::set<std::string> messages[3];
		for (int run = 0; run < 3; run++) {
			if (g_show) std::printf("    %s, %s:\n", sequence.c_str(), run == 0 ? "old barriers" : run == 1 ? "new barriers" : "new barriers and thread-count fence");
			counts[run]   = Record(card, sequence, run != 0, run == 2);
			messages[run] = g_hazards;
		}
		std::printf("%-10s %14zu hazards %14zu hazards %22zu hazards\n", sequence.c_str(), counts[0], counts[1], counts[2]);
		for (int run = 0; run < 3; run++) {
			for (const auto& text: messages[run]) std::printf("    [%d] %s\n", run, text.c_str());
		}
		good = good && (counts[0] != 0) == faulty && counts[1] == 0 && counts[2] == 0;
	}
	std::printf("other validation messages: %zu\n", g_other_count);
	good = good && g_other_count == 0;
	if (judge) std::printf(good ? "chain order on a card: as expected\n" : "chain order on a card: NOT as expected\n");
	return good || !judge ? 0 : 1;
}
