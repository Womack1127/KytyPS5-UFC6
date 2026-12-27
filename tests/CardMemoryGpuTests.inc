// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// shader_recompiler_compute_tests --card-memory-only: the log's "card-memory: " line against the allocator's own
// statistics, with the engine's allocator, caches and buffers on a real driver (Mesa's software card will do). After every
// step the groups have to add up to what vmaCalculateStatistics says, to the byte, and only the group that the step is
// about may have changed. Included by ShaderRecompilerComputeTests.cpp behind PerformanceMemoryTests.inc, whose access to the caches it uses.
#include "graphics/host_gpu/cardMemory.h"

#include <filesystem>
#include <fstream>
#include <thread>
#if defined(_WIN32)
#include <io.h>
#define KYTY_TEST_DUP    _dup
#define KYTY_TEST_DUP2   _dup2
#define KYTY_TEST_CLOSE  _close
#define KYTY_TEST_FILENO _fileno
#else
#include <unistd.h>
#define KYTY_TEST_DUP    dup
#define KYTY_TEST_DUP2   dup2
#define KYTY_TEST_CLOSE  close
#define KYTY_TEST_FILENO fileno
#endif

namespace Libs::Graphics {
namespace {

constexpr const char *CARD_MEMORY = "CardMemory";

// What the program writes to its log while this exists.
class LogCapture {
public:
  LogCapture()
      : m_path(std::filesystem::temp_directory_path() /
               ("card-memory-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".log")) {
    std::fflush(stdout);
    m_old = KYTY_TEST_DUP(KYTY_TEST_FILENO(stdout));
    m_file = std::fopen(m_path.string().c_str(), "ab");
    Require(CARD_MEMORY, "capture", m_old >= 0 && m_file != nullptr, "no temporary file");
    KYTY_TEST_DUP2(KYTY_TEST_FILENO(m_file), KYTY_TEST_FILENO(stdout));
  }
  ~LogCapture() { (void)End(); }
  std::vector<std::string> End() {
    auto lines = Lines();
    if (m_file != nullptr) {
      KYTY_TEST_DUP2(m_old, KYTY_TEST_FILENO(stdout));
      KYTY_TEST_CLOSE(m_old);
      std::fclose(m_file);
      m_file = nullptr;
      std::error_code error;
      std::filesystem::remove(m_path, error);
    }
    return lines;
  }
  // The "card-memory: " lines so far.
  std::vector<std::string> Lines() const {
    std::vector<std::string> lines;
    if (m_file != nullptr) {
      std::fflush(stdout);
      std::ifstream in(m_path);
      for (std::string line; std::getline(in, line);) {
        if (line.starts_with("card-memory: ")) {
          lines.push_back(line);
        }
      }
    }
    return lines;
  }

private:
  std::filesystem::path m_path;
  int m_old = -1;
  std::FILE *m_file = nullptr;
};

TextureCache::ImageDesc PictureDesc(uint64_t address, uint32_t width, uint32_t height) {
  TextureCache::ImageDesc desc{};
  desc.type = TextureCache::BindingType::Texture;
  desc.info.data = {address, uint64_t{width} * height * 4};
  desc.info.pixel_format = vk::Format::eR8G8B8A8Unorm;
  desc.info.guest_format = Prospero::BufferFormat::k8_8_8_8UNorm;
  desc.info.type = Prospero::ImageType::kColor2D;
  desc.info.extent = {width, height, 1};
  desc.info.resources = {1, 1};
  desc.info.pitch = width;
  desc.info.bytes_per_block = 4;
  desc.info.samples = 1;
  desc.info.tile_mode = Prospero::TileMode::kRenderTarget;
  desc.info.mip_layout[0] = {0, desc.info.data.size, width, height};
  desc.view_info.format = desc.info.pixel_format;
  desc.view_info.type = vk::ImageViewType::e2D;
  desc.view_info.aspect = vk::ImageAspectFlagBits::eColor;
  desc.view_info.usage = vk::ImageUsageFlagBits::eSampled;
  return desc;
}

using CardGroups = std::array<int64_t, CardMemory::Groups>;

// The counters now, checked against the allocator's public statistics (which walk through its blocks) and against
// what the last check saw: `changes` names every group that may differ, and by how much (-1: by any amount).
class CardMemoryBook {
public:
  explicit CardMemoryBook(GraphicContext &graphics) : m_graphics(graphics) {}

  void Check(const char *step, std::initializer_list<std::pair<CardMemory::Group, int64_t>> changes) {
    const auto now = CardMemory::Read();
    VmaTotalStatistics statistics{};
    vmaCalculateStatistics(m_graphics.allocator, &statistics);
    int64_t sum = 0;
    for (const auto bytes : now.groups) {
      sum += bytes;
    }
    const auto allocated = static_cast<int64_t>(statistics.total.statistics.allocationBytes);
    const auto blocks = static_cast<int64_t>(statistics.total.statistics.blockBytes);
    const bool adds_up = sum - now.direct == allocated && now.allocated == allocated && now.blocks == blocks &&
                         now.pc == 0 && now.groups[0] == 0;
    if (!adds_up) {
      std::printf("%s: groups %lld, of them past the allocator %lld; allocator %lld in blocks of %lld (line: %lld in "
                  "%lld, other %lld)\n",
                  step, static_cast<long long>(sum), static_cast<long long>(now.direct), static_cast<long long>(allocated),
                  static_cast<long long>(blocks), static_cast<long long>(now.allocated),
                  static_cast<long long>(now.blocks), static_cast<long long>(now.groups[0]));
    }
    Require(CARD_MEMORY, step, adds_up, "the groups do not add up to the allocator's total");
    for (size_t i = 0; i < CardMemory::Groups; i++) {
      int64_t wanted = 0;
      for (const auto &[group, bytes] : changes) {
        wanted = static_cast<size_t>(group) == i ? bytes : wanted;
      }
      const auto change = now.groups[i] - m_last[i];
      if (wanted != -1 && change != wanted) {
        std::printf("%s: %s changed by %lld, not by %lld\n", step, CardMemory::Names[i], static_cast<long long>(change),
                    static_cast<long long>(wanted));
      }
      Require(CARD_MEMORY, step, wanted == -1 || change == wanted, "a group did not change as it should");
    }
    m_last = now.groups;
    m_error = std::max(m_error, std::abs(sum - now.direct - allocated));
  }
  [[nodiscard]] int64_t Of(CardMemory::Group group) const { return m_last[static_cast<size_t>(group)]; }
  [[nodiscard]] int64_t Error() const { return m_error; }

private:
  GraphicContext &m_graphics;
  CardGroups m_last{};
  int64_t m_error = 0;
};

// A line's numbers behind the colon have to add up to the total in front of it (the engine's own, where the driver counts
// less: the software card reports what the whole PC uses). Returns the line's seconds.
int64_t CheckCardMemoryLine(const std::string &line) {
  int64_t seconds = 0, used = 0, ours = 0, sum = 0;
  const auto at = line.find(" at ");
  const auto colon = line.find(':', 13);
  Require(CARD_MEMORY, "line", at != std::string::npos && colon != std::string::npos &&
                                   line.size() <= CardMemory::MostCharacters,
          "the line has no total or is too long: " + line);
  const auto head = line.substr(at, colon - at);
  Require(CARD_MEMORY, "line", std::sscanf(head.c_str(), " at %" SCNd64 "s, %" SCNd64 " of ", &seconds, &used) == 2,
          "the driver's numbers are missing: " + line);
  if (const auto by = head.find("by the driver, "); by != std::string::npos) {
    Require(CARD_MEMORY, "line", std::sscanf(head.c_str() + by, "by the driver, %" SCNd64 " by us", &ours) == 1 && ours > used,
            "our own number is missing: " + line);
    used = ours;
  }
  std::string rest = line.substr(colon + 1);
  if (const auto tail = rest.find(';'); tail != std::string::npos) {
    rest.resize(tail);
  }
  for (const char *word : {" cached", " engine"}) {
    if (const auto found = rest.find(word); found != std::string::npos) {
      rest.erase(found, 7);
    }
  }
  char name[32];
  long long value = 0;
  int length = 0;
  for (const char *p = rest.c_str(); std::sscanf(p, " %31s %lld%n", name, &value, &length) == 2; p += length) {
    sum += value;
  }
  Require(CARD_MEMORY, "line", sum == used, "the line does not add up: " + line);
  return seconds;
}

void CheckCardMemory(VulkanHarness &vulkan) {
  using CardMemory::Group;
  const char *name = CARD_MEMORY;
  constexpr uint64_t base = 0x0000000280000000ull;
  constexpr uint64_t size = 0x4000000;
  // As the launcher and the game's profile set them (launch.c, main.cpp); a line every 2 seconds instead of every 30.
#if defined(_WIN32)
  _putenv_s("KYTY_STAGING_DEVICE", "1");
  _putenv_s("KYTY_GPU_DIRTY_TRACK", "1");
  _putenv_s("KYTY_CARD_MEMORY", "2");
#else
  setenv("KYTY_STAGING_DEVICE", "1", 1);
  setenv("KYTY_GPU_DIRTY_TRACK", "1", 1);
  setenv("KYTY_CARD_MEMORY", "2", 1);
#endif
  LogCapture log;
  auto graphics = std::make_unique<GraphicContext>();
  vulkan.OwnContext(*graphics);
  CardMemoryBook book(*graphics);
  book.Check("empty", {});
  {
    RenderContext context(*graphics);
    // The engine's own at the start of a game: all of it, and nothing that would be the game's.
    book.Check("start", {{Group::Copies, -1}, {Group::Table, -1}});
    Require(name, "table", book.Of(Group::Table) >= static_cast<int64_t>(BufferCache::BDA_PAGETABLE_SIZE),
            "the address table is not in its group");
    Require(name, "copies", book.Of(Group::Copies) >= int64_t{(512 + 512 + 64 + 64 + 128) << 20},
            "the copy rings are not in their group");
    const auto start = CardMemory::Read();

    int64_t direct_offset = -1;
    Require(name, "guest memory",
            LibKernel::Memory::KernelAllocateDirectMemory(0, LibKernel::Memory::KernelGetDirectMemorySize(), size,
                                                          0x10000, 0, &direct_offset) == 0,
            "allocation failed");
    void *mapped = reinterpret_cast<void *>(base);
    Require(name, "guest memory",
            LibKernel::Memory::KernelMapDirectMemory(&mapped, size, 0x3, 0x10, direct_offset, 0x10000) == 0 &&
                mapped == reinterpret_cast<void *>(base),
            "mapping failed");
    std::memset(mapped, 0x5a, size);
    auto &scheduler = context.GetCommandScheduler();
    auto &buffers = context.GetBufferCache();
    auto &textures = context.GetTextureCache();
    HW::Context registers{};
    HW::UserConfig user_config{};
    HW::Shader shaders{};
    scheduler.Begin(registers, user_config, shaders);

    // The game's buffers.
    const auto buffer = buffers.FindBuffer(base, 0x300000);
    Require(name, "buffer", buffers.GetBuffer(buffer).Size() >= 0x300000, "no buffer");
    book.Check("buffer", {{Group::Buffers, -1}});
    Require(name, "buffer", book.Of(Group::Buffers) >= 0x300000 && book.Of(Group::Buffers) < 0x400000,
            "the buffer's size is wrong");

    // A picture of the game, then the same one as a target: its memory moves over, once.
    auto desc = PictureDesc(base + 0x1000000, 1024, 512);
    const auto picture = textures.FindImage(desc);
    book.Check("texture", {{Group::Textures, -1}});
    const auto bytes = book.Of(Group::Textures);
    Require(name, "texture", bytes >= 1024 * 512 * 4, "the picture's size is wrong");
    desc.type = TextureCache::BindingType::RenderTarget;
    desc.view_info.usage = vk::ImageUsageFlagBits::eColorAttachment;
    for (int i = 0; i < 3; i++) {
      Require(name, "target", textures.FindRenderTarget(textures.FindImage(desc), desc) != nullptr, "no target view");
      book.Check("target", {{Group::Textures, i == 0 ? -bytes : 0}, {Group::Targets, i == 0 ? bytes : 0},
                            {Group::Buffers, -1}, {Group::Scratch, -1}, {Group::Idle, -1}});
    }
    Require(name, "target", picture == textures.FindImage(desc), "the target is another picture");

    // Working buffers: in use, then idle in their pool, which keeps them, then in use again.
    auto &tiler = TextureCacheTestAccess::Tiler(textures);
    scheduler.Finish();
    scheduler.Finish();
    book.Check("all idle", {{Group::Scratch, -1}, {Group::Idle, -1}});
    Require(name, "all idle", book.Of(Group::Scratch) == 0, "a working buffer is in use although nothing is drawn");
    (void)tiler.GetScratchBuffer(0x500000);
    book.Check("scratch", {{Group::Scratch, 0x500000}});
    scheduler.Finish();
    scheduler.Finish();
    book.Check("scratch idle", {{Group::Scratch, -0x500000}, {Group::Idle, 0x500000}});
    (void)tiler.GetScratchBuffer(0x500000);
    book.Check("scratch again", {{Group::Scratch, 0x500000}, {Group::Idle, -0x500000}});
    scheduler.Finish();
    scheduler.Finish();
    book.Check("scratch idle again", {{Group::Scratch, -0x500000}, {Group::Idle, 0x500000}});

    // What each extra drawing thread has.
    buffers.EnsureForkStream(2);
    book.Check("threads", {{Group::Threads, -1}});
    Require(name, "threads", book.Of(Group::Threads) >= int64_t{64 << 20}, "the threads' rings are not in their group");

    // Deleted pictures wait for the next one of the same kind; the 25th pushes the oldest out.
    vk::ImageCreateInfo create{};
    create.imageType = vk::ImageType::e2D;
    create.format = vk::Format::eR8G8B8A8Unorm;
    create.extent = {512, 512, 1};
    create.mipLevels = create.arrayLayers = 1;
    create.samples = vk::SampleCountFlagBits::e1;
    create.tiling = vk::ImageTiling::eOptimal;
    create.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
    create.initialLayout = vk::ImageLayout::eUndefined;
    std::array<VulkanImage, 30> kept;
    int64_t each = 0;
    for (auto &image : kept) {
      Require(name, "kept", graphics->CreateImage(create, image, Group::Screen), "no image");
      if (each == 0) {
        book.Check("screen", {{Group::Screen, -1}});
        each = book.Of(Group::Screen);
      } else {
        book.Check("screen", {{Group::Screen, each}});
      }
    }
    for (size_t i = 0; i < kept.size(); i++) {
      graphics->DeleteImage(kept[i]);
      book.Check("kept", {{Group::Screen, -each}, {Group::Kept, i < 24 ? each : 0}});
    }
    Require(name, "kept", graphics->CreateImage(create, kept[0], Group::FrameGen), "no image");
    book.Check("reused", {{Group::Kept, -each}, {Group::FrameGen, each}});
    graphics->DeleteImage(kept[0]);
    book.Check("kept again", {{Group::Kept, each}, {Group::FrameGen, -each}});

    // Memory taken past the allocator: the overlay's library.
    const auto device = static_cast<VkDevice>(graphics->device);
    const auto counted = [&](const char *function) {
      return CardMemory::CountedFunction(function, VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr(device, function));
    };
    Require(name, "past the allocator",
            counted("vkCreateBuffer") == VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr(device, "vkCreateBuffer") &&
                counted("vkNoSuchFunction") == nullptr,
            "the driver's other functions are not passed on");
    const auto allocate = reinterpret_cast<PFN_vkAllocateMemory>(counted("vkAllocateMemory"));
    const auto release = reinterpret_cast<PFN_vkFreeMemory>(counted("vkFreeMemory"));
    VkMemoryAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    info.allocationSize = 0x700000;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    Require(name, "past the allocator", allocate(device, &info, nullptr, &memory) == VK_SUCCESS, "no memory");
    book.Check("past the allocator", {{Group::Overlay, 0x700000}});
    release(device, memory, nullptr);
    release(device, VK_NULL_HANDLE, nullptr);
    book.Check("given back", {{Group::Overlay, -0x700000}});

    // Four threads at once: what is left afterwards is what was there before.
    {
      std::vector<std::jthread> threads;
      for (uint32_t t = 0; t < 4; t++) {
        threads.emplace_back([&, t] {
          for (uint32_t i = 0; i < 300; i++) {
            const auto group = static_cast<Group>(1 + (t + i) % static_cast<uint32_t>(Group::Scratch));
            VkBufferCreateInfo buffer_info{};
            buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            buffer_info.size = 4096ull * (1 + i % 64);
            buffer_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
            VmaAllocationCreateInfo allocation_info{};
            allocation_info.usage = VMA_MEMORY_USAGE_AUTO;
            VkBuffer made = VK_NULL_HANDLE;
            VmaAllocation allocation = nullptr;
            if (CardMemory::CreateBuffer(group, graphics->allocator, &buffer_info, &allocation_info, &made, &allocation) ==
                VK_SUCCESS) {
              CardMemory::Move(static_cast<Group>(1 + (t + i + 5) % static_cast<uint32_t>(Group::Scratch)), graphics->allocator,
                               allocation);
              CardMemory::DestroyBuffer(graphics->allocator, made, allocation);
            }
            if (i % 50 == 0) {
              (void)CardMemory::Read();
            }
          }
        });
      }
    }
    book.Check("four threads", {});
    CardMemory::DestroyBuffer(graphics->allocator, VK_NULL_HANDLE, nullptr);

    // No memory: the line comes at once, on this thread.
    const auto before = log.Lines().size();
    auto huge = create;
    huge.format = vk::Format::eR32G32B32A32Sfloat;
    huge.extent = {16384, 16384, 1};
    huge.arrayLayers = 2048;
    VulkanImage none;
    Require(name, "no memory", !graphics->CreateImage(huge, none, Group::Targets), "8 TiB were there");
    auto lines = log.Lines();
    size_t failed = 0;
    for (size_t i = before; i < lines.size(); i++) {
      if (lines[i].starts_with("card-memory: failed at ")) {
        failed++;
        (void)CheckCardMemoryLine(lines[i]);
      }
    }
    Require(name, "no memory", failed == 1, "the failed request did not write one line");
    book.Check("no memory", {});

    // A card over the engine's limit (of one byte, here). The first cleanup over it brings a line at once; after that every
    // line says so, two seconds apart, however often the cleanups get over it, and with the groups of that moment.
    const auto count = [&](const char *start) {
      size_t n = 0;
      for (const auto &line : log.Lines()) {
        n += line.starts_with(start) ? 1 : 0;
      }
      return n;
    };
    const auto cleanups = [&] {
      BufferCacheTestAccess::SetGarbageCollectionThresholds(buffers, UINT64_MAX, UINT64_MAX);
      buffers.RunGarbageCollector();
      BufferCacheTestAccess::SetGarbageCollectionThresholds(buffers, 0, 0);
      buffers.RunGarbageCollector();
    };
    CardMemory::SetLimit(1);
    const auto tight_before = count("card-memory: tight at ");
    const auto began = std::chrono::steady_clock::now();
    const auto until = began + std::chrono::seconds(30);
    while (count("card-memory: tight at ") < tight_before + 2 && std::chrono::steady_clock::now() < until) {
      cleanups();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const auto now_lines = count("card-memory: now at ");
    VulkanImage late; // what the card holds changes while it stays over the limit
    auto large = create;
    large.extent = {4096, 4096, 1};
    Require(name, "tight", graphics->CreateImage(large, late, Group::Threads), "no image");
    const auto last_tight = count("card-memory: tight at ");
    while (count("card-memory: tight at ") < last_tight + 2 && std::chrono::steady_clock::now() < until) {
      cleanups();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const auto took = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - began).count();
    const auto tight = count("card-memory: tight at ") - tight_before;
    Require(name, "tight", tight >= 4, "a card over the limit gets no lines");
    Require(name, "tight", tight <= static_cast<size_t>(took / 2) + 2, "more lines than one in two seconds");
    Require(name, "tight", count("card-memory: now at ") == now_lines, "a card over the limit is called normal");
    lines = log.Lines();
    int64_t last_seconds = -1, last_tight_seconds = -1;
    std::string newest;
    for (const auto &line : lines) {
      const auto seconds = CheckCardMemoryLine(line);
      Require(name, "time", seconds >= last_seconds, "the time goes back");
      last_seconds = seconds;
      if (line.starts_with("card-memory: tight")) {
        Require(name, "tight", seconds > last_tight_seconds, "two lines about a card over the limit at the same time");
        last_tight_seconds = seconds;
      }
      newest = line.starts_with("card-memory: tight") ? line : newest;
    }
    Require(name, "tight", newest.find(", limit 0:") != std::string::npos, "the limit is missing");
    Require(name, "tight", newest.find(" threads 128") != std::string::npos, "the newest line has an old split: " + newest);
    graphics->DeleteImage(late);

    scheduler.Finish();
    PerformanceMemoryTestAccess::ClearImageGpuModified(textures, picture);
    PerformanceMemoryTestAccess::Retire(textures, picture);
    scheduler.Finish();
    scheduler.Finish();
    context.UnmapMemory(base, size);
    scheduler.Shutdown();
    Require(name, "guest memory", LibKernel::Memory::KernelMunmap(base, size) == 0 &&
                                      LibKernel::Memory::KernelReleaseDirectMemory(direct_offset, size) == 0,
            "release failed");
    // For NOTES.md and whoever reads the test's output.
    const auto shown = log.End();
    std::printf("engine's own at the start: %s\n",
                CardMemory::Line(CardMemory::Why::Now, start).c_str());
    for (const auto &line : shown) {
      if (line.starts_with("card-memory: failed") || &line == &shown.back()) {
        std::printf("%s\n", line.c_str());
      }
    }
  }
  // Everything is given back; only the pictures kept for reuse are left, and they are the allocator's rest, too.
  const auto last = CardMemory::Read();
  for (size_t i = 1; i < CardMemory::Groups; i++) {
    Require(name, "end", last.groups[i] == 0 || static_cast<Group>(i) == Group::Kept, "a group is not empty at the end");
  }
  Require(name, "end", last.groups[0] == 0 && last.groups[static_cast<size_t>(Group::Kept)] == last.allocated,
          "the groups do not add up at the end");
  std::printf("[host]    %-32s ok (largest difference between the groups and the allocator: %lld bytes)\n", name,
              static_cast<long long>(book.Error()));
  std::fflush(stdout);
  std::_Exit(0); // (The pictures kept for reuse stay in their list: the allocator cannot go in this program.)
}

} // namespace
} // namespace Libs::Graphics
