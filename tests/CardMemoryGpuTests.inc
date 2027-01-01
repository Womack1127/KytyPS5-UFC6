// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// --card-give-back-only, at the end of this file: what a card over its limit gets back (KYTY_CARD_GIVE_BACK, giveBack.h).
//
// shader_recompiler_compute_tests --card-memory-only: the log's "card-memory: " line against the allocator's own
// statistics, with the engine's allocator, caches and buffers on a real driver (Mesa's software card will do). After every
// step the groups have to add up to what vmaCalculateStatistics says, to the byte, and only the group that the step is
// about may have changed. Included by ShaderRecompilerComputeTests.cpp behind PerformanceMemoryTests.inc, whose access to the caches it uses.
#include "graphics/host_gpu/cardMemory.h"
#include "graphics/host_gpu/handleRegistry.h"
#include "graphics/host_gpu/renderer/threadSampler.h"

#include <filesystem>
#include <fstream>
#include <numeric>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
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
  // `prefix`: which lines Lines() gives.
  explicit LogCapture(std::string prefix = "card-memory: ")
      : m_prefix(std::move(prefix)), m_path(std::filesystem::temp_directory_path() /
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
  // The lines so far that begin with the prefix.
  std::vector<std::string> Lines() const {
    std::vector<std::string> lines;
    if (m_file != nullptr) {
      std::fflush(stdout);
      std::ifstream in(m_path);
      for (std::string line; std::getline(in, line);) {
        if (line.starts_with(m_prefix)) {
          lines.push_back(line);
        }
      }
    }
    return lines;
  }

private:
  std::string m_prefix;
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
                                   line.size() <= (line.find("; freed since the start") != std::string::npos ? CardMemory::MostCharactersNow
                                                                                                             : CardMemory::MostCharacters),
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

    // Of two equal ones the one that waits longest goes first (KYTY_CARD_GIVE_BACK is off).
    {
      const auto one = tiler.GetScratchBuffer(0x700000).buffer, two = tiler.GetScratchBuffer(0x700000).buffer;
      scheduler.Finish();
      scheduler.Finish();
      Require(name, "order", one != two && tiler.GetScratchBuffer(0x700000).buffer == one && tiler.GetScratchBuffer(0x700000).buffer == two,
              "the working buffers go round in another order");
      scheduler.Finish();
      scheduler.Finish();
      book.Check("order", {{Group::Idle, 2 * 0x700000}});
    }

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

    // KYTY_CARD_GIVE_BACK is off (it is without a word): a card over every limit keeps both lists, however old they are.
    for (int i = 0; i < 700; i++) {
      context.TickFrame();
    }
    (void)textures.FindImage(desc); // (The game's picture is in use: it stays, too.)
    scheduler.Finish();
    scheduler.Finish();
    book.Check("off", {{Group::Buffers, -1}, {Group::Scratch, -1}, {Group::Idle, -1}});
    Require(name, "off", book.Of(Group::Idle) >= 0x500000 && book.Of(Group::Kept) == 24 * each, "the lists are empty");
    PerformanceMemoryTestAccess::SetLimits(textures, 0, 0, 0);
    for (int i = 0; i < 5; i++) {
      textures.RunGarbageCollector();
      context.TickFrame();
    }
    book.Check("off", {});
    PerformanceMemoryTestAccess::SetLimits(textures, UINT64_MAX, UINT64_MAX, UINT64_MAX);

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

// The driver for the engine's allocator, with counters: how many buffers and pictures were really made and destroyed, and a
// card of 8 GiB whose memory in use is what the allocator took from it plus 1 GiB. (The software card reports what the whole
// PC uses, which moves by itself.)
struct CountedCard {
  static inline PFN_vkGetInstanceProcAddr get_instance = nullptr;
  static inline PFN_vkGetDeviceProcAddr get_device = nullptr;
  static inline PFN_vkCreateBuffer create_buffer = nullptr;
  static inline PFN_vkDestroyBuffer destroy_buffer = nullptr;
  static inline PFN_vkCreateImage create_image = nullptr;
  static inline PFN_vkDestroyImage destroy_image = nullptr;
  static inline PFN_vkAllocateMemory allocate = nullptr;
  static inline PFN_vkFreeMemory release = nullptr;
  static inline PFN_vkGetPhysicalDeviceMemoryProperties2 properties = nullptr;
  static inline std::atomic<int64_t> buffers_made{0}, buffers_gone{0}, images_made{0}, images_gone{0}, held{0};
  static inline std::atomic<int64_t> buffer_bytes_gone{0}, image_bytes_gone{0}; // by the driver's own sizes
  static inline std::atomic<int64_t> room{INT64_MAX};                           // no memory past this many bytes in use
  static inline std::atomic<int> images_to_fail{0};                             // so many requests for a picture fail ...
  static inline std::atomic<VkResult> picture_error{VK_ERROR_OUT_OF_DEVICE_MEMORY}; // ... with this
  static inline std::unordered_map<uint64_t, int64_t> objects;                  // sizes of buffers and pictures
  static inline std::atomic<TextureCache *> cache{nullptr}; // while set: how many went with its lock held
  static inline std::atomic<int64_t> gone_locked{0};
  static inline std::mutex mutex;
  static inline std::unordered_map<VkDeviceMemory, int64_t> sizes;

  static int64_t Forget(uint64_t object) {
    std::scoped_lock lock(mutex);
    const auto found = objects.find(object);
    const auto bytes = found != objects.end() ? found->second : 0;
    if (found != objects.end()) {
      objects.erase(found);
    }
    return bytes;
  }
  static VKAPI_ATTR VkResult VKAPI_CALL CreateBuffer(VkDevice device, const VkBufferCreateInfo *info,
                                                     const VkAllocationCallbacks *callbacks, VkBuffer *buffer) {
    const auto result = create_buffer(device, info, callbacks, buffer);
    if (result == VK_SUCCESS) {
      buffers_made++;
      VkMemoryRequirements needs{};
      VULKAN_HPP_DEFAULT_DISPATCHER.vkGetBufferMemoryRequirements(device, *buffer, &needs);
      std::scoped_lock lock(mutex);
      objects[reinterpret_cast<uint64_t>(*buffer)] = static_cast<int64_t>(needs.size);
    }
    return result;
  }
  static VKAPI_ATTR void VKAPI_CALL DestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks *callbacks) {
    if (buffer == VK_NULL_HANDLE) {
      return;
    }
    buffers_gone++;
    buffer_bytes_gone += Forget(reinterpret_cast<uint64_t>(buffer));
    gone_locked += cache != nullptr && PerformanceMemoryTestAccess::LockHeld(*cache) ? 1 : 0;
    destroy_buffer(device, buffer, callbacks);
  }
  static VKAPI_ATTR VkResult VKAPI_CALL CreateImage(VkDevice device, const VkImageCreateInfo *info,
                                                    const VkAllocationCallbacks *callbacks, VkImage *image) {
    for (int left = images_to_fail; left > 0;) {
      if (images_to_fail.compare_exchange_weak(left, left - 1)) {
        return picture_error;
      }
    }
    const auto result = create_image(device, info, callbacks, image);
    if (result == VK_SUCCESS) {
      images_made++;
      VkMemoryRequirements needs{};
      VULKAN_HPP_DEFAULT_DISPATCHER.vkGetImageMemoryRequirements(device, *image, &needs);
      std::scoped_lock lock(mutex);
      objects[reinterpret_cast<uint64_t>(*image)] = static_cast<int64_t>(needs.size);
    }
    return result;
  }
  static VKAPI_ATTR void VKAPI_CALL DestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks *callbacks) {
    if (image == VK_NULL_HANDLE) {
      return;
    }
    images_gone++;
    image_bytes_gone += Forget(reinterpret_cast<uint64_t>(image));
    gone_locked += cache != nullptr && PerformanceMemoryTestAccess::LockHeld(*cache) ? 1 : 0;
    destroy_image(device, image, callbacks);
  }
  static VKAPI_ATTR VkResult VKAPI_CALL Allocate(VkDevice device, const VkMemoryAllocateInfo *info,
                                                 const VkAllocationCallbacks *callbacks, VkDeviceMemory *memory) {
    if (held + static_cast<int64_t>(info->allocationSize) > room) {
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    const auto result = allocate(device, info, callbacks, memory);
    if (result == VK_SUCCESS) {
      std::scoped_lock lock(mutex);
      sizes[*memory] = static_cast<int64_t>(info->allocationSize);
      held += static_cast<int64_t>(info->allocationSize);
    }
    return result;
  }
  static VKAPI_ATTR void VKAPI_CALL Free(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks *callbacks) {
    {
      std::scoped_lock lock(mutex);
      if (const auto found = sizes.find(memory); found != sizes.end()) {
        held -= found->second;
        sizes.erase(found);
      }
    }
    release(device, memory, callbacks);
  }
  static VKAPI_ATTR void VKAPI_CALL Properties(VkPhysicalDevice device, VkPhysicalDeviceMemoryProperties2 *out) {
    properties(device, out);
    for (auto *next = static_cast<VkBaseOutStructure *>(out->pNext); next != nullptr; next = next->pNext) {
      if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT) {
        auto *budget = reinterpret_cast<VkPhysicalDeviceMemoryBudgetPropertiesEXT *>(next);
        budget->heapUsage[0] = static_cast<VkDeviceSize>(held.load() + (int64_t{1} << 30));
        budget->heapBudget[0] = VkDeviceSize{8} << 30;
      }
    }
  }
  template <typename Function>
  static PFN_vkVoidFunction Swap(PFN_vkVoidFunction found, Function &real, Function counted) {
    real = found != nullptr ? reinterpret_cast<Function>(found) : real;
    return found != nullptr ? reinterpret_cast<PFN_vkVoidFunction>(counted) : nullptr;
  }
  static PFN_vkVoidFunction Found(const char *name, PFN_vkVoidFunction found) {
    const std::string_view text = name;
    return text == "vkCreateBuffer"     ? Swap(found, create_buffer, &CreateBuffer)
           : text == "vkDestroyBuffer"  ? Swap(found, destroy_buffer, &DestroyBuffer)
           : text == "vkCreateImage"    ? Swap(found, create_image, &CreateImage)
           : text == "vkDestroyImage"   ? Swap(found, destroy_image, &DestroyImage)
           : text == "vkAllocateMemory" ? Swap(found, allocate, &Allocate)
           : text == "vkFreeMemory"     ? Swap(found, release, &Free)
           : text == "vkGetPhysicalDeviceMemoryProperties2" ? Swap(found, properties, &Properties)
                                                            : found;
  }
  static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Device(VkDevice device, const char *name) {
    return Found(name, get_device(device, name));
  }
  static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Instance(VkInstance instance, const char *name) {
    const auto found = get_instance(instance, name);
    return std::strcmp(name, "vkGetDeviceProcAddr") == 0 ? reinterpret_cast<PFN_vkVoidFunction>(&Device) : Found(name, found);
  }

  // While this exists, an allocator that is made gets these functions.
  CountedCard() {
    get_instance = std::exchange(VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr, &Instance);
    get_device = std::exchange(VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr, &Device);
  }
  ~CountedCard() {
    VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr = get_instance;
    VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr = get_device;
  }
};

// KYTY_CARD_GIVE_BACK=1 with the engine's own allocator, tiler and texture cache. To be run three ways: as it is, with
// -fsanitize=thread or address, and under the Khronos validation layer (VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation), which
// sees a buffer or a picture that is destroyed while the card still uses it, or used afterwards.
void CheckCardGiveBack(VulkanHarness &vulkan) {
  using CardMemory::Group;
  const char *name = "CardGiveBack";
  constexpr uint64_t base = 0x0000000280000000ull;
  constexpr uint64_t size = 0x4000000;
  constexpr int64_t MiB = 1 << 20;
#if defined(_WIN32)
  _putenv_s("KYTY_CARD_GIVE_BACK", "1");
  _putenv_s("KYTY_DEFERRED_HANDLE_CHECK", "1");
  _putenv_s("KYTY_CARD_MEMORY", "2");
#else
  setenv("KYTY_CARD_GIVE_BACK", "1", 1);
  setenv("KYTY_DEFERRED_HANDLE_CHECK", "1", 1); // the register of dead handles is on
  setenv("KYTY_CARD_MEMORY", "2", 1);
#endif
  LogCapture log;
  auto graphics = std::make_unique<GraphicContext>();
  {
    CountedCard counted;
    vulkan.OwnContext(*graphics);
  }
  Require(name, "card", CountedCard::properties != nullptr && CountedCard::create_buffer != nullptr &&
                            CountedCard::destroy_image != nullptr && CountedCard::release != nullptr,
          "the allocator did not take the counted functions");
  CardMemoryBook book(*graphics);
  int64_t idle_entries = 0, kept_entries = 0; // given back so far ...
  int64_t idle_total = 0, kept_total = 0;     // ... in bytes, as the driver counts them
  {
    RenderContext context(*graphics);
    book.Check("start", {{Group::Copies, -1}, {Group::Table, -1}});
    auto &scheduler = context.GetCommandScheduler();
    auto &textures = context.GetTextureCache();
    auto &tiler = TextureCacheTestAccess::Tiler(textures);
    HW::Context registers{};
    HW::UserConfig user_config{};
    HW::Shader shaders{};
    scheduler.Begin(registers, user_config, shaders);

    const auto limits = [&](uint64_t pressure, uint64_t critical) {
      PerformanceMemoryTestAccess::SetLimits(textures, pressure == UINT64_MAX ? UINT64_MAX : 0, pressure, critical);
    };
    constexpr uint64_t never = UINT64_MAX;
    const auto frames = [&](int count) {
      for (int i = 0; i < count; i++) {
        context.TickFrame();
      }
    };
    // What was handed out in this submission is in its list afterwards (twice deferred).
    const auto finish = [&] {
      scheduler.Finish();
      scheduler.Finish();
    };
    // A working buffer that the card really writes, as the tiler's callers do.
    const auto take = [&](uint64_t bytes, uint32_t value) {
      const auto scratch = tiler.GetScratchBuffer(bytes);
      scheduler.EndRendering();
      scheduler.Current().Handle().fillBuffer(scratch.buffer, 0, bytes, value);
      return scratch;
    };
    const auto picture_info = [](uint32_t side) {
      vk::ImageCreateInfo create{};
      create.imageType = vk::ImageType::e2D;
      create.format = vk::Format::eR8G8B8A8Unorm;
      create.extent = {side, side, 1};
      create.mipLevels = create.arrayLayers = 1;
      create.samples = vk::SampleCountFlagBits::e1;
      create.tiling = vk::ImageTiling::eOptimal;
      create.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
      create.initialLayout = vk::ImageLayout::eUndefined;
      return create;
    };
    // A picture that the card clears; deleted when the card is done with it. Returns its size.
    const auto kept_picture = [&](uint32_t side) {
      VulkanImage image;
      const auto before = CardMemory::Read().groups[static_cast<size_t>(Group::Screen)];
      Require(name, "picture", graphics->CreateImage(picture_info(side), image, Group::Screen), "no picture");
      const auto bytes = CardMemory::Read().groups[static_cast<size_t>(Group::Screen)] - before;
      scheduler.EndRendering();
      const auto command = scheduler.Current().Handle();
      vk::ImageMemoryBarrier barrier{};
      barrier.dstAccessMask = vk::AccessFlagBits::eTransferWrite;
      barrier.oldLayout = vk::ImageLayout::eUndefined;
      barrier.newLayout = vk::ImageLayout::eTransferDstOptimal;
      barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.image = image.image;
      barrier.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
      command.pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eTransfer, {}, 0, nullptr, 0,
                              nullptr, 1, &barrier);
      const vk::ClearColorValue color{};
      command.clearColorImage(image.image, vk::ImageLayout::eTransferDstOptimal, &color, 1, &barrier.subresourceRange);
      finish();
      graphics->DeleteImage(image);
      return bytes;
    };

    // What the driver was asked to destroy between two moments, when nothing else can destroy a buffer or a picture meanwhile.
    struct Went {
      int64_t buffers = CountedCard::buffers_gone, pictures = CountedCard::images_gone;
      int64_t buffer_bytes = CountedCard::buffer_bytes_gone, picture_bytes = CountedCard::image_bytes_gone;
    };
    const auto count = [&](const Went &before) {
      const Went now;
      idle_entries += now.buffers - before.buffers;
      kept_entries += now.pictures - before.pictures;
      idle_total += now.buffer_bytes - before.buffer_bytes;
      kept_total += now.picture_bytes - before.picture_bytes;
    };
    // The newest line's numbers, asked for with a request that fails: exactly what the driver got.
    const auto check_total = [&](const char *what) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1100)); // (one "failed" line a second at most)
      CardMemory::Failed();
      const auto line = log.Lines().back();
      long long idle_mib = 0, kept_mib = 0;
      const auto at = line.find("; freed");
      Require(name, what, at != std::string::npos, "the line does not tell what was given back: " + line);
      const auto idle_at = line.find(" idle ", at), kept_at = line.find(" kept ", at);
      (void)(idle_at != std::string::npos && std::sscanf(line.c_str() + idle_at, " idle %lld", &idle_mib));
      (void)(kept_at != std::string::npos && std::sscanf(line.c_str() + kept_at, " kept %lld", &kept_mib));
      const auto rounded = [](int64_t bytes) { return (bytes + (int64_t{1} << 19)) >> 20; };
      Require(name, what, idle_mib == rounded(idle_total) && kept_mib == rounded(kept_total),
              "the driver got " + std::to_string(idle_total >> 20) + " and " + std::to_string(kept_total >> 20) + " MiB: " + line);
      return line;
    };

    std::string shown_retry;

    // 0. A working buffer that a scope hands out is not idle before the card is done with it.
    {
      TileManager::ScratchScope scope(tiler);
      (void)take(2 * MiB, 9);
    }
    book.Check("scope closed", {{Group::Scratch, 2 * MiB}});
    limits(0, 0);
    frames(400);
    textures.RunGarbageCollector();
    book.Check("scope closed, on the card", {});
    // It waits 60 frames from when it came back, not from when it was taken.
    finish();
    book.Check("scope done", {{Group::Scratch, -2 * MiB}, {Group::Idle, 2 * MiB}});
    frames(59);
    textures.RunGarbageCollector();
    book.Check("used until lately", {});
    {
      const Went before;
      frames(1);
      textures.RunGarbageCollector();
      count(before);
      book.Check("old now", {{Group::Idle, -2 * MiB}});
    }

    // 1. Both lists are full, one working buffer is in use. Nothing goes while there is room.
    limits(never, never);
    std::vector<int64_t> idle, kept;
    std::vector<uint64_t> handles; // of the idle ones
    for (int i = 0; i < 10; i++) {
      idle.push_back((3 + i) * MiB);
      handles.push_back(reinterpret_cast<uint64_t>(
          static_cast<VkBuffer>(take(static_cast<uint64_t>(idle.back()), 0x11111111).buffer)));
    }
    finish();
    for (uint32_t i = 0; i < 24; i++) {
      kept.push_back(kept_picture(64 * (i + 1)));
    }
    const auto held = take(16 * MiB, 0xcafe1234);
    const auto all = [](const std::vector<int64_t> &list) { return std::accumulate(list.begin(), list.end(), int64_t{0}); };
    book.Check("full lists", {{Group::Scratch, 16 * MiB}, {Group::Idle, all(idle)}, {Group::Kept, all(kept)}});
    frames(400);
    textures.RunGarbageCollector();
    book.Check("room", {});

    // 2. Over a limit: two of each a frame, the oldest first, and what is in use stays.
    const auto step = [&](const char *what, const auto &collect) {
      int64_t idle_bytes = 0, kept_bytes = 0;
      const Went before;
      for (int i = 0; i < 2 && !idle.empty(); i++) {
        idle_bytes += idle.front();
        idle.erase(idle.begin());
      }
      for (int i = 0; i < 2 && !kept.empty(); i++) {
        kept_bytes += kept.front();
        kept.erase(kept.begin());
      }
      const auto buffers = CountedCard::buffers_gone.load(), images = CountedCard::images_gone.load();
      collect();
      book.Check(what, {{Group::Idle, -idle_bytes}, {Group::Kept, -kept_bytes}});
      Require(name, what, CountedCard::buffers_gone - buffers == (idle_bytes != 0 ? 2 : 0) &&
                              CountedCard::images_gone - images == (kept_bytes != 0 ? 2 : 0),
              "the driver did not get back what the lists lost");
      for (int i = 0; i < 2 && idle_bytes != 0; i++) {
        Require(name, what, HandleRegistry::IsDead(handles.front()), "a freed buffer counts as alive in the register");
        handles.erase(handles.begin());
      }
      count(before);
      collect(); // (Collections come many times a frame.)
      book.Check(what, {});
    };
    const auto small = all(idle) + all(kept);
    const auto held_before = CountedCard::held.load();
    CountedCard::cache = &textures;
    limits(0, never);
    step("over the pressure limit", [&] { textures.RunGarbageCollector(); });
    limits(0, 0);
    textures.RunGarbageCollector();
    book.Check("still the same frame", {});
    frames(1);
    step("before a new picture", [&] { (void)PerformanceMemoryTestAccess::CollectOnMiss(textures); });
    while (!idle.empty() || !kept.empty()) {
      frames(1);
      step("over the critical limit", [&] { textures.RunGarbageCollector(); });
    }
    Require(name, "emptied", book.Of(Group::Idle) == 0 && book.Of(Group::Kept) == 0 && book.Of(Group::Scratch) == 16 * MiB,
            "the lists are not empty, or the buffer in use is gone");
    Require(name, "emptied", CountedCard::gone_locked == 0, "something was freed with the texture cache's lock held");
    CountedCard::cache = nullptr;
    const auto returned = held_before - CountedCard::held;
    const auto after_burst = check_total("told after a burst");
    // The lines after that, with nothing new: the total stays.
    const auto later = check_total("told later");
    Require(name, "told later", later.find("; freed so far ") == std::string::npos || later.find(", new 0") != std::string::npos,
            "the line says something new went: " + later);
    // The one in use still has what the card wrote before all that.
    {
      Libs::Graphics::Buffer readback(*graphics, scheduler, MemoryUsage::Download, 0, vk::BufferUsageFlagBits::eTransferDst,
                                      16 * MiB);
      vk::MemoryBarrier barrier{};
      barrier.srcAccessMask = vk::AccessFlagBits::eTransferWrite;
      barrier.dstAccessMask = vk::AccessFlagBits::eTransferRead;
      const auto command = scheduler.Current().Handle();
      command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eTransfer, {}, 1, &barrier, 0,
                              nullptr, 0, nullptr);
      const vk::BufferCopy copy{0, 0, static_cast<vk::DeviceSize>(16 * MiB)};
      command.copyBuffer(held.buffer, readback.Handle(), 1, &copy);
      scheduler.Finish();
      readback.Invalidate(0, 16 * MiB);
      const auto *words = reinterpret_cast<const uint32_t *>(readback.Mapped().data());
      Require(name, "in use", std::all_of(words, words + 4 * MiB, [](uint32_t word) { return word == 0xcafe1234; }),
              "the working buffer in use lost its contents");
    }
    finish();
    book.Check("in use, then idle", {{Group::Scratch, -16 * MiB}, {Group::Idle, 16 * MiB}});

    // 3. What was used lately stays: a picture for 60 frames over the critical limit and 300 over the pressure limit.
    const auto waits = [&](const char *what, uint64_t critical, int wanted) {
      limits(0, critical);
      const Went before;
      const auto bytes = kept_picture(256);
      book.Check(what, {{Group::Kept, bytes}, {Group::Idle, -1}});
      int waited = 0;
      while (CardMemory::Read().groups[static_cast<size_t>(Group::Kept)] != 0 && waited < 1000) {
        frames(1);
        waited++;
        textures.RunGarbageCollector();
      }
      count(before);
      book.Check(what, {{Group::Kept, -bytes}, {Group::Idle, -1}});
      Require(name, what, waited == wanted, ("it went after " + std::to_string(waited) + " frames").c_str());
    };
    {
      const Went before;
      frames(400);
      textures.RunGarbageCollector(); // (The 16 MiB of above.)
      count(before);
    }
    book.Check("the last one", {{Group::Idle, -16 * MiB}});
    waits("a second over the critical limit", 0, 60);
    waits("five seconds over the pressure limit", never, 300);

    // A cleanup that finds nothing to give back does not use up the frame: the next one of the same frame, when the card got over the
    // critical limit meanwhile, still gives back what is old enough for that.
    {
      const Went before;
      limits(0, never);
      const auto bytes = kept_picture(256);
      frames(100);
      textures.RunGarbageCollector();
      book.Check("nothing yet", {{Group::Kept, bytes}, {Group::Idle, -1}});
      limits(0, 0);
      textures.RunGarbageCollector();
      book.Check("later in the same frame", {{Group::Kept, -bytes}, {Group::Idle, -1}});
      count(before);
    }

    // 4. No ping-pong: 100 rounds of the same work over the critical limit, with the collector in every frame. A frame's need stays
    //    in the pool also when the work comes only every 90 frames.
    limits(0, 0);
    for (const int apart : {1, 90}) {
      const auto needs = [&] {
        (void)take(5 * MiB, 1);
        (void)take(5 * MiB, 2);
        (void)take(12 * MiB, 3);
        finish();
        (void)take(5 * MiB, 4); // (one of the first two again)
        finish();
        for (int i = 0; i < apart; i++) {
          textures.RunGarbageCollector();
          frames(1);
        }
      };
      needs();
      const auto made = CountedCard::buffers_made.load(), gone = CountedCard::buffers_gone.load();
      for (int round = 0; round < 100; round++) {
        needs();
      }
      Require(name, "100 rounds", CountedCard::buffers_made == made && CountedCard::buffers_gone == gone,
              ("rounds " + std::to_string(apart) + " frames apart made " + std::to_string(CountedCard::buffers_made - made) +
               " buffers").c_str());
      Require(name, "100 rounds", CardMemory::Read().groups[static_cast<size_t>(Group::Idle)] == 22 * MiB, "the pool grew");
    }
    // Two frames in turn that need different buffers: together more than one frame's need, but none is old.
    {
      const Went before;
      const auto turn = [&](int round) {
        (void)take(static_cast<uint64_t>(round % 2 == 0 ? 30 : 14) * MiB, 5);
        finish();
        textures.RunGarbageCollector();
        frames(1);
      };
      turn(0);
      turn(1);
      const auto made = CountedCard::buffers_made.load();
      for (int round = 0; round < 100; round++) {
        turn(round);
      }
      Require(name, "in turn", CountedCard::buffers_made == made, "a buffer of the frame before was given back");
      frames(400);
      for (int i = 0; i < 3; i++, frames(1)) {
        textures.RunGarbageCollector();
      }
      count(before);
      book.Check("in turn", {{Group::Idle, -1}});
      Require(name, "in turn", book.Of(Group::Idle) == 0, "old buffers stay"); // (Nor do the 22 MiB of above.)
    }
    // Pictures: one that is deleted and made anew three times in every frame.
    {
      (void)kept_picture(300);
      const auto made = CountedCard::images_made.load();
      for (int round = 0; round < 100; round++) {
        for (int i = 0; i < 3; i++) {
          (void)kept_picture(300);
        }
        textures.RunGarbageCollector();
        frames(1);
      }
      Require(name, "100 rounds", CountedCard::images_made == made, "a picture was made in every round");
    }
    book.Check("100 rounds", {{Group::Idle, -1}, {Group::Kept, -1}});

    // 5. After loading: 12 buffers of one size, of which a frame then needs only one. The other 11 go, although they fit.
    for (int i = 0; i < 12; i++) {
      (void)take(13 * MiB, 5);
    }
    finish();
    book.Check("loading", {{Group::Idle, 12 * 13 * MiB}});
    const Went before_loading;
    const auto made_before = CountedCard::buffers_made.load();
    for (int i = 0; i < 400; i++) {
      (void)take(13 * MiB, 6);
      finish();
      textures.RunGarbageCollector();
      frames(1);
    }
    count(before_loading);
    book.Check("after loading", {{Group::Idle, 13 * MiB - 12 * 13 * MiB}, {Group::Kept, -1}});
    Require(name, "after loading", CountedCard::buffers_made == made_before && book.Of(Group::Idle) == 13 * MiB &&
                                       book.Of(Group::Kept) == 0, "too much stays, or a buffer was made anew");

    // 5b. The same while the card is behind: what a frame needs is still in use when the frame's first cleanups run and comes back
    //     between two of them. 16 old buffers of 10 MiB beside a frame's 200 MiB have to be gone in time all the same, once what
    //     loading needed is forgotten (300 frames at most), two a frame; and nothing of the 200 MiB is made anew.
    {
      const Went before;
      for (int i = 0; i < 16; i++) {
        (void)take(10 * MiB, 1);
      }
      finish();
      frames(400);
      int64_t made = 0;
      for (int f = 0; f < 320; f++) {
        for (int i = 0; i < 8; i++) {
          (void)tiler.GetScratchBuffer(25 * MiB); // (Not written: 128 GB in all.)
        }
        scheduler.Flush();
        textures.RunGarbageCollector();
        textures.RunGarbageCollector();
        finish();
        textures.RunGarbageCollector();
        frames(1);
        made = f == 1 ? CountedCard::buffers_made.load() : made;
      }
      Require(name, "card behind", CountedCard::buffers_made == made, "a frame's buffers were made anew");
      count(before);
      book.Check("card behind", {{Group::Idle, 200 * MiB - 13 * MiB}});
      // And with the frame's work on the card at EVERY cleanup.
      for (int i = 0; i < 16; i++) {
        (void)take(10 * MiB, 1);
      }
      finish();
      frames(400);
      const Went again;
      for (int f = 0; f < 320; f++) {
        for (int i = 0; i < 8; i++) {
          (void)tiler.GetScratchBuffer(25 * MiB); // (Not written: 128 GB in all.)
        }
        scheduler.Flush();
        textures.RunGarbageCollector();
        finish();
        frames(1);
      }
      count(again);
      book.Check("card always behind", {{Group::Idle, 0}});
    }

    // 6. The game's own pictures. (Not with -fsanitize=address: it takes the addresses where the console's memory has to be.)
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define KYTY_TEST_NO_GUEST_MEMORY 1
#endif
#endif
#if !defined(KYTY_TEST_NO_GUEST_MEMORY) && !defined(__SANITIZE_ADDRESS__)
    int64_t direct_offset = -1;
    void *mapped = reinterpret_cast<void *>(base);
    Require(name, "guest memory",
            LibKernel::Memory::KernelAllocateDirectMemory(0, LibKernel::Memory::KernelGetDirectMemorySize(), size, 0x10000, 0,
                                                          &direct_offset) == 0 &&
                LibKernel::Memory::KernelMapDirectMemory(&mapped, size, 0x3, 0x10, direct_offset, 0x10000) == 0 &&
                mapped == reinterpret_cast<void *>(base),
            "mapping failed");
    std::memset(mapped, 0x5a, size);
    const auto game_picture = [&] {
      auto desc = PictureDesc(base + 0x1000000, 1024, 512);
      return textures.FindImage(desc);
    };
    const auto collected = [&] {
      const Went before;
      textures.RunGarbageCollector();
      count(before);
    };
    // The cleanup throws one out that was not used for 30 frames. It gets into the kept list, and goes a second later.
    limits(never, never);
    auto picture = game_picture();
    finish();
    book.Check("game picture", {{Group::Textures, -1}, {Group::Idle, -1}, {Group::Buffers, -1}});
    const auto bytes = book.Of(Group::Textures);
    frames(30);
    limits(0, 0);
    collected();
    Require(name, "thrown out", !TextureCacheTestAccess::Contains(textures, picture), "an old picture stays on a full card");
    finish();
    book.Check("thrown out", {{Group::Textures, -bytes}, {Group::Kept, bytes}, {Group::Idle, -1}});
    frames(59);
    collected();
    book.Check("thrown out, kept", {{Group::Idle, -1}});
    frames(1);
    collected();
    book.Check("thrown out, given back", {{Group::Kept, -bytes}, {Group::Idle, -1}});

    // What nobody uses goes first: two large deleted pictures bring the card below its limit, and a picture of the game that was
    // not used for 30 frames stays. Without them the same cleanup throws it out.
    for (const bool enough : {true, false}) {
      limits(never, never);
      int64_t large = 0;
      if (enough) {
        large = kept_picture(8192) + kept_picture(8190);
        Require(name, "first", large > 500 * MiB, "the pictures are too small for memory of their own");
      }
      frames(70);
      picture = game_picture();
      finish();
      frames(30);
      const auto limit = graphics->GetDeviceMemoryUsage() - 100 * MiB;
      limits(limit, limit);
      const auto before = CountedCard::held.load();
      collected();
      Require(name, "first", before - CountedCard::held == large, "the driver did not get the memory back");
      Require(name, "first", TextureCacheTestAccess::Contains(textures, picture) == enough,
              enough ? "a picture of the game went although enough was given back" : "a full card keeps an old picture");
    }
    limits(never, never);
    finish();
    book.Check("first", {{Group::Textures, -1}, {Group::Kept, -1}, {Group::Idle, -1}});

    // 6b. No memory for a picture of the game, in the middle of a lookup, with the cache's lock held (InsertImage, image.cpp): the
    //     request fails twice (the pool of small pictures, then memory of its own), the lists are emptied, the third succeeds.
    {
      (void)take(6 * MiB, 3);
      finish();
      (void)kept_picture(128);
      frames(1); // (Nothing here is old: the age does not count now.)
      std::this_thread::sleep_for(std::chrono::milliseconds(1100));
      const auto in_use = take(9 * MiB, 0x77777777);
      book.Check("before the picture", {{Group::Idle, -1}, {Group::Kept, -1}, {Group::Scratch, 9 * MiB}});
      const Went before;
      CountedCard::images_to_fail = 2;
      auto desc = PictureDesc(base + 0x2000000, 640, 320);
      picture = textures.FindImage(desc);
      Require(name, "tried again", CountedCard::images_to_fail == 0 && TextureCacheTestAccess::Contains(textures, picture), "no picture");
      count(before);
      const auto line = log.Lines().back();
      Require(name, "tried again", line.starts_with("card-memory: rescued at ") && line.find(" kept, retry ok: ") != std::string::npos,
              "no line about it: " + line);
      book.Check("tried again", {{Group::Textures, -1}, {Group::Idle, -book.Of(Group::Idle)}, {Group::Kept, -book.Of(Group::Kept)}});
      Require(name, "tried again", book.Of(Group::Idle) == 0 && book.Of(Group::Kept) == 0 && book.Of(Group::Scratch) == 9 * MiB &&
                                       !HandleRegistry::IsDead(reinterpret_cast<uint64_t>(static_cast<VkBuffer>(in_use.buffer))),
              "the lists are not empty, or the buffer in use went");
      scheduler.Current().Handle().fillBuffer(in_use.buffer, 0, 9 * MiB, 0x12121212); // (The card still can.)
      finish();
      book.Check("tried again, done", {{Group::Scratch, -9 * MiB}, {Group::Idle, 9 * MiB}});
    }
    context.UnmapMemory(base, size);
#endif

    // 6c. The card is really full: no more from the driver than now. A picture and a working buffer with memory of their own only get
    //     it when the lists are emptied; without anything to empty the second try fails, too, and the picture is refused as before.
    {
      const auto full = [&](const char *what, const char *end, const auto &request) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        CountedCard::room = CountedCard::held.load();
        // (The driver also destroys the picture or buffer that found no memory, so the lists' own bytes count here.)
        const auto before = CardMemory::Read().groups;
        request();
        CountedCard::room = INT64_MAX;
        idle_total += before[static_cast<size_t>(Group::Idle)];
        kept_total += before[static_cast<size_t>(Group::Kept)];
        const auto line = log.Lines().back();
        Require(name, what, line.starts_with(std::strstr(end, "retry ok") != nullptr ? "card-memory: rescued at " : "card-memory: failed at ") &&
                                line.find(end) != std::string::npos, "another line: " + line);
        (void)CheckCardMemoryLine(line);
        return line;
      };
      limits(never, never);
      (void)kept_picture(8400); // (All of these are larger than the allocator's blocks of 256 MiB: none finds room inside one.)
      VulkanImage image, second;
      shown_retry = full("full, a kept picture", " kept, retry ok: ", [&] {
        Require(name, "full", graphics->CreateImage(picture_info(8200), image, Group::Screen), "the kept picture's memory was not used");
      });
      Require(name, "full", CardMemory::Read().groups[static_cast<size_t>(Group::Kept)] == 0, "a kept picture stays");
      (void)kept_picture(8400);
      (void)full("full, a working buffer", " 1 kept, retry ok: ", [&] { (void)take(262 * MiB, 4); });
      finish();
      (void)full("full, an idle buffer", "emptied 1 idle, 0 kept, retry ok: ", [&] {
        Require(name, "full", graphics->CreateImage(picture_info(8210), second, Group::Screen), "the idle buffer's memory was not used");
      });
      VulkanImage none;
      (void)full("full, nothing left", "emptied 0 idle, 0 kept, retry failed: ", [&] {
        Require(name, "full", !graphics->CreateImage(picture_info(8400), none, Group::Screen) && none.image == nullptr &&
                                  GraphicContext::LastCreateImageError() == vk::Result::eErrorOutOfDeviceMemory,
                "there was memory");
      });
      // The end of a game is always told, once, also when the log has just had a "failed" line; and the same again at once.
      for (int i = 0; i < 2; i++) {
        CardMemory::Failed();
        const auto lines = log.Lines().size();
        CountedCard::images_to_fail = 4; // (two ways to ask, twice)
        Require(name, "always told", !graphics->CreateImage(picture_info(96), none, Group::Textures) && CountedCard::images_to_fail == 0,
                "there was memory");
        const auto after = log.Lines();
        Require(name, "always told", after.size() == lines + 1 && after.back().starts_with("card-memory: failed at ") &&
                                         after.back().find(", retry failed: ") != std::string::npos,
                "a failure of the second try is not told, or twice: " + after.back());
      }
      graphics->DeleteImage(image);
      graphics->DeleteImage(second);
      book.Check("full", {{Group::Idle, -1}, {Group::Kept, -1}});
    }

    // 6d. Only for a request that found no memory on the card: any other error is refused as before, and the lists stay.
    {
      (void)take(6 * MiB, 3);
      finish();
      (void)kept_picture(128);
      const auto before = CardMemory::Read().groups;
      VulkanImage none;
      for (const auto error : {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_UNKNOWN}) {
        CountedCard::picture_error = error;
        CountedCard::images_to_fail = 2;
        Require(name, "another error", !graphics->CreateImage(picture_info(96), none, Group::Textures) && CountedCard::images_to_fail == 0 &&
                                           GraphicContext::LastCreateImageError() == static_cast<vk::Result>(error),
                "the request was tried again");
      }
      CountedCard::picture_error = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      const auto now = CardMemory::Read().groups;
      Require(name, "another error", now[static_cast<size_t>(Group::Idle)] == before[static_cast<size_t>(Group::Idle)] &&
                                         now[static_cast<size_t>(Group::Kept)] == before[static_cast<size_t>(Group::Kept)],
              "the lists were emptied");
    }

    // 6e. Frame generation asks for its pictures again in every frame when they are refused (FrameGen::Capture, the overlay's layer) and
    //     the game goes on without them: 200 frames of the same work with such a refusal make no buffer and no picture anew.
    {
      limits(never, never);
      const auto frame = [&](bool refuse) {
        for (int i = 0; i < 6; i++) {
          (void)tiler.GetScratchBuffer(static_cast<uint64_t>(3 + 4 * i) * MiB);
        }
        finish();
        (void)kept_picture(140);
        if (refuse) { // (while the frame's buffers and the picture wait for the next frame)
          VulkanImage none;
          CountedCard::images_to_fail = 1000; // (however often it is asked for)
          Require(name, "refused in every frame", !graphics->CreateImage(picture_info(96), none, Group::FrameGen), "there was memory");
          CountedCard::images_to_fail = 0;
        }
        frames(1);
      };
      frame(false);
      const auto buffers = CountedCard::buffers_made.load(), pictures = CountedCard::images_made.load();
      for (int i = 0; i < 200; i++) {
        frame(true);
      }
      Require(name, "refused in every frame", CountedCard::buffers_made == buffers && CountedCard::images_made == pictures,
              std::to_string(CountedCard::buffers_made - buffers) + " buffers and " + std::to_string(CountedCard::images_made - pictures) +
                  " pictures were made anew in 200 frames");
      book.Check("refused in every frame", {{Group::Idle, -1}, {Group::Kept, -1}});
    }

    // 7. All at once: two threads that make and delete pictures (the screen's, frame generation's), one that takes working
    //    buffers (the scheduler's thread for early results), the 2-second line, and a card over its limit. The pictures are of
    //    four kinds, four others every 100 frames, so at most 22 are kept: none goes because a 25th comes. Now and then there is no
    //    memory for one, and the thread that asked empties both lists, while the others use them.
    {
      const Went before;
      std::atomic<bool> stop{false};
      const auto kind = [](uint32_t i) {
        return static_cast<uint32_t>(64 + 16 * (g_game_frames.load(std::memory_order_relaxed) / 100 % 5) + 4 * (i % 4));
      };
      std::atomic<int> refused{0};
      std::vector<std::jthread> threads;
      for (uint32_t t = 0; t < 2; t++) {
        threads.emplace_back([&, t] {
          for (uint32_t i = 0; !stop; i++) {
            VulkanImage image;
            while (!graphics->CreateImage(picture_info(kind(i + t)), image, Group::Screen)) {
              refused++; // (The second try can meet the next failure.)
            }
            graphics->DeleteImage(image);
            std::this_thread::sleep_for(std::chrono::microseconds(100));
          }
        });
      }
      limits(0, 0);
      for (int i = 0; i < 600; i++) {
        scheduler.DeferPriorityOperation([&, i] {
          for (int j = 0; j < 4; j++) {
            (void)tiler.GetScratchBuffer(static_cast<uint64_t>(1 + i / 40) * MiB);
            std::this_thread::sleep_for(std::chrono::microseconds(50));
          }
        });
        (void)take(static_cast<uint64_t>(1 + i / 30) * MiB, 7);
        scheduler.Flush(); // (Without a wait: the other thread takes its buffer while this one gives some back.)
        textures.RunGarbageCollector();
        if (i % 50 == 49) {
          CountedCard::images_to_fail = 2;
        }
        if (i % 4 == 0) {
          scheduler.Finish();
        }
        frames(3);
      }
      stop = true;
      threads.clear();
      finish();
      finish(); // (The other thread's last ones came a submission later.)
      CountedCard::images_to_fail = 0;
      Require(name, "threads", CountedCard::buffers_gone - before.buffers > 20 && CountedCard::images_gone - before.pictures > 20 && refused < 12,
              "nothing was given back meanwhile, or pictures were refused");
      count(before);
      book.Check("threads", {{Group::Idle, -1}, {Group::Kept, -1}, {Group::Textures, -1}}); // (The game's last picture is old.)
    }

    // 8. The lines: every one adds up, and the last one tells exactly what the driver got back.
    const auto end_line = check_total("told at the end");
    for (const auto &line : log.Lines()) {
      (void)CheckCardMemoryLine(line);
      Require(name, "lines", line.find("; freed ") != std::string::npos || line.find(", retry ") != std::string::npos,
              "a line does not say what was given back: " + line);
    }
    std::string newest = "(none)";
    for (const auto &line : log.End()) {
      newest = line.starts_with("card-memory: tight") || line.starts_with("card-memory: now") ? line : newest;
    }
    for (const auto &line : {after_burst, later, shown_retry, newest, end_line}) {
      std::printf("%s\n", line.c_str());
    }
    std::printf("small ones: %lld MiB left the lists, the driver got %lld MiB of it (the rest is free room in the allocator's blocks)\n",
                static_cast<long long>(small >> 20), static_cast<long long>(returned >> 20));
    std::printf("given back: %lld idle in %lld MiB, %lld kept in %lld MiB\n", static_cast<long long>(idle_entries),
                static_cast<long long>(idle_total >> 20), static_cast<long long>(kept_entries), static_cast<long long>(kept_total >> 20));
    scheduler.Finish();
    scheduler.Shutdown();
#if !defined(KYTY_TEST_NO_GUEST_MEMORY) && !defined(__SANITIZE_ADDRESS__)
    Require(name, "guest memory", LibKernel::Memory::KernelMunmap(base, size) == 0 &&
                                      LibKernel::Memory::KernelReleaseDirectMemory(direct_offset, size) == 0,
            "release failed");
#endif
  }
  // The list of kept pictures outlives the caches. Empty, everything is back: the allocator can go.
  while (CardMemory::GiveBackKept(graphics->allocator, {GiveBack::Most, 0}, UINT64_MAX).entries != 0) {
  }
  book.Check("end", {{Group::Copies, -1}, {Group::Table, -1}, {Group::Idle, -1}, {Group::Kept, -1}});
  Require(name, "end", CardMemory::Read().allocated == 0 && CountedCard::buffers_made == CountedCard::buffers_gone &&
                           CountedCard::images_made == CountedCard::images_gone,
          "something was not given back at the end");
  graphics->DestroyAllocator();
  Require(name, "end", CountedCard::held == 0, "the driver did not get all memory back");
  std::printf("[host]    %-32s ok (largest difference between the groups and the allocator: %lld bytes)\n", name,
              static_cast<long long>(book.Error()));
}

} // namespace
} // namespace Libs::Graphics
