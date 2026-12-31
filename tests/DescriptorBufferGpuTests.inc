// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// More of --descriptor-buffer-only, --descriptor-buffer-check-only (the same with KYTY_VERIFY_DESCRIPTOR_BUFFER=1, whose own
// comparisons are tested here, too) and --draw-template-hit-only. Behind DrawTemplateGpuTests.inc, whose scene it uses:
// CheckEngineSteps: a step of the engine's own (detiler, thread counts, copies, clears) between two equal steps of the game.
// CheckDescriptorBufferCheck: wrong buffers, pictures, samplers and places are counted under their names, right ones never.
// CheckHitPrograms: a new shader, picture or buffer in the place of one that is gone does not get its stored draw.
// CheckHitLayouts: a hit that reads one of its pictures through a typed buffer leaves every layout as the normal way does.
#include "graphics/host_gpu/renderer/cache/dccClearResolver.h"
#include "graphics/host_gpu/renderer/cache/dirtyRefresh.h"
#include "graphics/host_gpu/renderer/cache/htileWriter.h"
#include "graphics/host_gpu/renderer/dispatchThreadGroups.h"
#include "graphics/host_gpu/renderer/engineSets.h"
#include "graphics/host_gpu/renderer/image/blitHelper.h"
#include "graphics/host_gpu/renderer/image/tiler.h"
#include "graphics/host_gpu/renderer/meshIndirect.h"

#include <cstdlib>
#include <malloc.h>
#include <new>

// Memory that is given back is handed out again at once for the next request of its size, as Windows and jemalloc like to do:
// else it depends on the library whether a new object gets an old one's address. For large blocks, while a test asks for it.
namespace {
struct ReusedMemory {
  static constexpr size_t Least = 2048, Slots = 64;
  static size_t SizeOf(void *memory) {
#if defined(_WIN32)
    return _msize(memory);
#else
    return malloc_usable_size(memory);
#endif
  }
  std::mutex lock;
  std::array<void *, Slots> blocks{};
  uint64_t handed_out = 0;
};
std::atomic<bool> g_reuse_memory{false};
ReusedMemory g_reused_memory;
} // namespace
// (The checkers for threads and addresses bring their own operator new, which must stay.)
#define KYTY_TEST_REUSED_MEMORY 1
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#undef KYTY_TEST_REUSED_MEMORY
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#undef KYTY_TEST_REUSED_MEMORY
#endif
#endif
#if defined(KYTY_TEST_REUSED_MEMORY)
void *operator new(size_t bytes) {
  if (bytes >= ReusedMemory::Least && g_reuse_memory.load(std::memory_order_relaxed)) {
    std::scoped_lock guard(g_reused_memory.lock);
    for (auto &block : g_reused_memory.blocks) {
      if (block != nullptr) {
        if (const auto size = ReusedMemory::SizeOf(block); size >= bytes && size < bytes + 64) {
          g_reused_memory.handed_out++;
          return std::exchange(block, nullptr);
        }
      }
    }
  }
  if (void *memory = std::malloc(bytes != 0 ? bytes : 1); memory != nullptr) {
    return memory;
  }
  throw std::bad_alloc();
}
void operator delete(void *memory) noexcept {
  if (memory != nullptr && g_reuse_memory.load(std::memory_order_relaxed) && ReusedMemory::SizeOf(memory) >= ReusedMemory::Least) {
    std::scoped_lock guard(g_reused_memory.lock);
    for (auto &block : g_reused_memory.blocks) {
      if (block == nullptr) {
        block = memory;
        return;
      }
    }
  }
  std::free(memory);
}
void operator delete(void *memory, size_t) noexcept { ::operator delete(memory); }
#endif

namespace Libs::Graphics {
namespace {

void EndTestContext(std::unique_ptr<GraphicContext> &graphics) {
  while (CardMemory::GiveBackKept(graphics->allocator, {GiveBack::Most, 0}, UINT64_MAX).entries != 0) {
  }
  graphics->DestroyAllocator();
}

uint64_t Sum(const std::array<uint64_t, DescriptorHeap::VerifyDiffCount> &counts) {
  uint64_t sum = 0;
  for (const auto count : counts) {
    sum += count;
  }
  return sum;
}

// Runs under each group of descriptor buffers. `checked`: with KYTY_VERIFY_DESCRIPTOR_BUFFER=1.
void CheckEngineSteps(VulkanHarness &vulkan, bool checked) {
  constexpr const char *name = "DescriptorBufferSteps";
  using Scene = DrawTemplateScene;
  using Access = DrawTemplateTestAccess;
  auto graphics = std::make_unique<GraphicContext>();
  vulkan.OwnContext(*graphics);
  {
    Scene scene(*graphics);
    auto &heap = scene.context.GetDescriptorHeap();
    auto &scheduler = scene.scheduler;
    auto &textures = scene.context.GetTextureCache();
    auto &tiler = TextureCacheTestAccess::Tiler(textures);
    scene.Buffer(12, Scene::Constants, 16);
    scene.Draw();
    const auto first = Access::Targets(scene.executor);
    // Memory for the engine's steps: they read zeros and write what nobody looks at.
    Buffer in(*graphics, scheduler, MemoryUsage::DeviceLocal, 0, AllFlags, 65536), out(*graphics, scheduler, MemoryUsage::DeviceLocal, 0, AllFlags, 65536);
    const auto command = [&] {
      scheduler.EndRendering();
      return scheduler.Current().Handle();
    };
    command().fillBuffer(in.Handle(), 0, 65536, 0u);
    DispatchThreadGroups groups(*graphics, scheduler);
    DccClearResolver dcc(*graphics, scheduler);
    HtileWriter htile(*graphics);
    DirtyRefresh refresh(*graphics, scheduler);
    MeshIndirectArgs mesh(*graphics);
    const auto refresh_words = DirtyRefresh::SlotWords(2048);
    const auto slot = refresh.Allocate(refresh_words);
    refresh.RecordClear(command(), slot, refresh_words);
    // A linear picture in the cache: the dirty refresh writes into it.
    scene.AnyPicture(Scene::Texture + 0x6000, 0);
    scene.Draw();
    const auto found = TextureCacheTestAccess::FindImages(textures, Scene::Texture + 0x6000, 256, false);
    Require(name, "picture", found.size() == 1, "not in the cache");
    scene.Picture(Scene::Texture);

    float tiled = 0;
    struct Step {
      const char *name;
      std::function<void()> run;
      bool available = true;
    };
    const std::vector<Step> steps{
        {"detiler, for a tiled picture",
         [&] {
           scene.Write(Scene::OtherTexture + 0x2000, ++tiled);
           scene.AnyPicture(Scene::OtherTexture + 0x2000, 1);
           scene.Draw();
           scene.Picture(Scene::Texture);
         }},
        {"color transform", [&] { tiler.TransformColor({in.Handle(), 0, 64}, {out.Handle(), 0, 64}, ColorTransform::SwapBgra16, false); }},
        {"16 bit depth",
         [&] {
           tiler.ConvertD16({in.Handle(), 0, 32}, {out.Handle(), 0, 64}, TileManager::D16Direction::Promote, true,
                            {.width = 4, .height = 4, .layers = 1, .source_row_stride = 8, .target_row_stride = 16, .source_slice_stride = 32, .target_slice_stride = 64});
         }},
        {"search for missing pages", [&] { scene.context.GetBufferCache().ProcessFaultBuffer(); }},
        {"thread counts", [&] { groups.Record(command(), in, 0, out, 0, {64, 1, 1}, {}, 0, 65535, 0, false, true, true); }},
        {"mesh arguments", [&] { mesh.Record(command(), in, 0, out, 0, {.index_limit = 10, .plain = true}); }, g_mesh_shader_there},
        {"DCC clear", [&] { dcc.Record(command(), in, 0, 256, 1, 1, false); }, dcc.Available()},
        {"HTILE",
         [&] {
           htile.Record(command(), in.Handle(), 4096, out, 0,
                        {.width = 32, .height = 32, .layers = 1, .row_texels = 32, .slice_texels = 1024, .layer_bytes = HtileWriter::LayerBytes(32, 32)});
         },
         htile.Available()},
        {"dirty refresh",
         [&] {
           auto &image = textures.GetImage(found[0]);
           ImageViewInfo view{};
           view.format = vk::Format::eR32Uint;
           view.usage = vk::ImageUsageFlagBits::eStorage;
           const auto native = command();
           image.Transit(vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite, {}, native);
           refresh.RecordRefresh(native, in.Handle(), 0, 2048, slot, refresh_words, {image.FindView(view), 1, 8, 8, 2});
         },
         refresh.Available()},
        {"copy with another size",
         [&] {
           auto &source = textures.GetImage(first[0]), &target = textures.GetImage(first[1]);
           ImageViewInfo view{};
           view.format = source.backing.format;
           view.usage = vk::ImageUsageFlagBits::eSampled;
           textures.GetBlitHelper().ScaleColor(command(), source, source.FindView(view), {16, 16}, target, target.backing.format, {32, 32});
           scheduler.Current().InvalidateGraphicsState(); // As its caller does (renderPssr.cpp).
         }},
    };
    // What a step leaves out when it is like the one before it, it has to send again behind a step of the engine's own.
    float value = 1000;
    uint32_t tested = 0;
    std::string wrong; // All kinds that go wrong are named.
    const auto want = [&](bool right, const std::string &what) {
      if (!right && wrong.size() < 40000) {
        wrong += "\n  " + what;
      }
    };
    const auto differ = [&] { return Sum(Access::Differences(heap)); };
    for (const auto &step : steps) {
      if (!step.available) {
        std::printf("[gpu]     %-32s not on this card: %s\n", name, step.name);
        continue;
      }
      for (uint32_t round = 0; round < 3; round++) {
        const auto say = std::string(step.name) + ", round " + std::to_string(round);
        // Two compute steps in a row; the engine's; the third one.
        scene.Compute(value += 1);
        auto left_out = Access::LeftOut(heap);
        scene.Compute(value += 1);
        Require(name, say.c_str(), Access::LeftOut(heap) == left_out + 1, "the second of two equal compute steps sends its sets again");
        auto engine = t_engine_sets;
        step.run();
        Require(name, say.c_str(), t_engine_sets > engine, "the engine did not do this step");
        auto sent = Access::Sent(heap);
        scene.Compute(value += 1);
        const bool compute_sent = Access::Sent(heap) == sent + 1;
        scene.Buffer(12, Scene::Written, 64);
        scene.Word(value);
        scene.Draw();
        auto seen = scene.Middle(vulkan);
        want(seen[1] == value && seen[2] == value,
             say + ": the compute step behind it wrote " + std::to_string(seen[1]) + " in place of " + std::to_string(value));
        want(compute_sent, say + ": the compute step behind it does not say where its sets are");
        // The same with draws.
        scene.Buffer(12, Scene::Constants + 4 * (round + 1), 4);
        scene.Draw();
        left_out = Access::LeftOut(heap);
        scene.Draw();
        Require(name, say.c_str(), Access::LeftOut(heap) == left_out + 1, "the second of two equal draws sends its sets again");
        engine = t_engine_sets;
        step.run();
        sent = Access::Sent(heap);
        scene.Buffer(12, Scene::Constants + 4 * (round + 1), 4);
        scene.Word(value += 1);
        scene.Draw();
        const bool draw_sent = Access::Sent(heap) == sent + 1;
        seen = scene.Middle(vulkan);
        want(seen == std::array<float, 4>{0.25f, 1.5f + static_cast<float>(round), value, 1.0f}, say + ": the draw behind it has another picture");
        want(draw_sent, say + ": the draw behind it does not say where its sets are");
      }
      tested++;
    }
    Require(name, "steps of the engine", wrong.empty(), wrong);
    // Steps with their size in threads, from memory (the engine counts the groups before each): two and more in a row.
    constexpr uint64_t threads = Scene::Base + 0xb0000;
    const std::array<uint32_t, 3> count{64, 1, 1};
    std::memcpy(reinterpret_cast<void *>(threads), count.data(), sizeof(count));
    for (uint32_t i = 0; i < 6; i++) {
      scene.ComputeRegisters(value += 1);
      const auto engine = t_engine_sets;
      Require(name, "size in threads",
              scene.executor.DispatchIndirect(0, scheduler.Current(), threads, 0x41u | Pm4::COMPUTE_DISPATCH_INITIATOR_USE_THREAD_DIMENSIONS, false, false),
              "not made");
      Require(name, "size in threads", t_engine_sets > engine, "the engine did not count the groups");
      if (i % 2u == 1) {
        scene.Buffer(12, Scene::Written, 64);
        scene.Draw();
        Require(name, "size in threads", scene.Middle(vulkan)[1] == value, std::to_string(scene.Middle(vulkan)[1]) + " in place of " + std::to_string(value));
      }
    }
    Require(name, "check", !checked || (Access::Verified(heap) > 200 && differ() == 0),
            std::to_string(differ()) + " differences in " + std::to_string(Access::Verified(heap)) + " draws and steps");
    scheduler.Finish();
    refresh.Free(slot, refresh_words);
    std::printf("[gpu]     %-32s ok (%u kinds of steps%s)\n", name, tested,
                checked ? (", " + std::to_string(Access::Verified(heap)) + " draws and steps compared").c_str() : "");
  }
  EndTestContext(graphics);
}

// What the check says of right and of wrong descriptors; what it costs.
void CheckDescriptorBufferCheck(VulkanHarness &vulkan, bool checked) {
  constexpr const char *name = "DescriptorBufferCheck";
  using Scene = DrawTemplateScene;
  using Access = DrawTemplateTestAccess;
  auto graphics = std::make_unique<GraphicContext>();
  vulkan.OwnContext(*graphics);
  {
    Scene scene(*graphics);
    auto &heap = scene.context.GetDescriptorHeap();
    auto &scheduler = scene.scheduler;
    // (Time: draws and compute steps with other user data and another buffer each, as this group has it.)
    const auto time = [&](const char *what, uint32_t count, const std::function<void(uint32_t)> &make) {
      double best = 1e9;
      for (uint32_t round = 0; round < 5; round++) {
        make(0);
        const auto start = std::chrono::steady_clock::now();
        for (uint32_t i = 0; i < count; i++) {
          make(i);
        }
        best = std::min(best, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / count);
        scheduler.Finish();
      }
      std::printf("[gpu]     %-32s %s, %s: %.2f us each\n", name, what, checked ? "checked" : "not checked", best);
    };
    time("draws", 500, [&](uint32_t i) {
      scene.Word(static_cast<float>(i));
      scene.Buffer(12, Scene::Constants + (i % 8u) * 4u, 4);
      scene.Draw();
    });
    time("compute steps", 500, [&](uint32_t i) { scene.Compute(static_cast<float>(i)); });
    if (!checked) {
      Require(name, "off", Access::Verified(heap) == 0, "compared without the switch");
      scheduler.Finish();
    } else {
      LogCapture log("descriptor-buffer");
      using Diffs = std::array<uint64_t, DescriptorHeap::VerifyDiffCount>;
      const auto fail = [&](const char *step, const std::string &why) {
        std::string text = why;
        for (const auto &line : log.End()) {
          text += "\n  " + line;
        }
        Require(name, step, false, text);
      };
      // `make`, a draw or a compute step, `undo`: what was counted, and whether a line says it.
      const auto wrong = [&](const char *step, bool compute, const std::function<void()> &make, const std::function<void()> &undo, std::initializer_list<DescriptorHeap::VerifyDiff> kinds,
                             const char *text) {
        const auto go = [&] { compute ? scene.Compute(1) : scene.Draw(); };
        go();
        go();
        const auto before = Access::Differences(heap);
        const auto verified = Access::Verified(heap);
        const auto lines = log.Lines().size();
        make();
        go();
        const auto after = Access::Differences(heap);
        undo();
        Diffs wanted{};
        for (const auto kind : kinds) {
          wanted[kind] = 1;
        }
        for (size_t i = 0; i < after.size(); i++) {
          if ((after[i] != before[i]) != (wanted[i] != 0)) {
            fail(step, "kind " + std::to_string(i) + ": " + std::to_string(after[i] - before[i]) + " differences");
          }
        }
        const auto all = log.Lines();
        if (std::none_of(all.begin() + static_cast<std::ptrdiff_t>(lines), all.end(), [&](const auto &line) { return line.find(text) != std::string::npos; })) {
          fail(step, "no line says so");
        }
        if (Access::Verified(heap) != verified + 1) {
          fail(step, "not counted as compared");
        }
        go();
        go();
        if (Access::Differences(heap) != after) {
          fail(step, "a difference where there is none");
        }
      };
      if (std::ranges::any_of(Access::Differences(heap), [](uint64_t n) { return n != 0; }) || Access::Verified(heap) < 5000) {
        fail("right descriptors", "differences, or nothing compared: " + std::to_string(Access::Verified(heap)));
      }
      scene.Buffer(12, Scene::Constants, 4);
      // A buffer that the heap remembers wrongly (its size; the draw reads the same bytes).
      const auto kept_buffers = Access::BufferDescriptors(heap);
      const auto larger = [&] {
        for (auto &entry : Access::BufferDescriptors(heap)) {
          entry.bytes[8] ^= entry.size != 0 ? 0x40u : 0u;
        }
      };
      const auto buffers_back = [&] { Access::BufferDescriptors(heap) = kept_buffers; };
      scene.Draw();
      wrong("buffer of a draw", false, [&] { larger(); }, [&] { larger(); }, {DescriptorHeap::DiffBuffer, DescriptorHeap::DiffCache}, "buffer: another descriptor (");
      wrong("buffer of a compute step", true, [&] { larger(); }, [&] { larger(); }, {DescriptorHeap::DiffBuffer, DescriptorHeap::DiffCache}, "buffer: another descriptor (");
      buffers_back();
      // A picture that it takes for another one.
      scene.Picture(Scene::OtherTexture);
      scene.Draw();
      scene.Picture(Scene::Texture);
      scene.Draw();
      const auto kept_pictures = Access::PictureDescriptors(heap);
      wrong("picture", false,
            [&] {
              auto &entries = Access::PictureDescriptors(heap);
              std::vector<size_t> used;
              for (size_t i = 0; i < entries.size(); i++) {
                if (entries[i].size != 0) {
                  used.push_back(i);
                }
              }
              if (used.size() < 2) {
                fail("picture", "one picture alone");
              }
              for (size_t i = 0; i < used.size(); i++) {
                entries[used[i]].bytes = kept_pictures[used[(i + 1) % used.size()]].bytes;
              }
            },
            [&] { Access::PictureDescriptors(heap) = kept_pictures; }, {DescriptorHeap::DiffPicture, DescriptorHeap::DiffCache}, "picture: another descriptor (");
      // A sampler: another filter.
      const auto sampler = [&](uint32_t filter) { scene.shaders.SetPsUserSgpr(10, filter, HW::UserSgprType::Unknown); };
      sampler(0x01500000u);
      scene.Draw();
      sampler(0);
      scene.Draw();
      const auto kept_samplers = Access::SamplerDescriptors(heap);
      wrong("sampler", false,
            [&] {
              auto &entries = Access::SamplerDescriptors(heap);
              std::vector<size_t> used;
              for (size_t i = 0; i < entries.size(); i++) {
                if (entries[i].size != 0) {
                  used.push_back(i);
                }
              }
              if (used.size() != 2 || kept_samplers[used[0]].bytes == kept_samplers[used[1]].bytes) {
                fail("sampler", std::to_string(used.size()) + " samplers, or they are the same to the card");
              }
              std::swap(entries[used[0]].bytes, entries[used[1]].bytes);
            },
            [&] { Access::SamplerDescriptors(heap) = kept_samplers; }, {DescriptorHeap::DiffSampler, DescriptorHeap::DiffCache}, "sampler: another descriptor (");
      // A set that the engine pushes past PushEngineSet, so that nothing is sent again: what error 1 of the critic was.
      const vk::DescriptorSetLayoutBinding binding{0, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eCompute | vk::ShaderStageFlagBits::eFragment};
      vk::DescriptorSetLayoutCreateInfo set_info{};
      set_info.flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
      set_info.bindingCount = 1;
      set_info.pBindings = &binding;
      vk::DescriptorSetLayout set_layout;
      Require(name, "layout", graphics->device.createDescriptorSetLayout(&set_info, nullptr, &set_layout) == vk::Result::eSuccess, "no layout");
      vk::PipelineLayoutCreateInfo layout_info{};
      layout_info.setLayoutCount = 1;
      layout_info.pSetLayouts = &set_layout;
      vk::PipelineLayout layout;
      Require(name, "layout", graphics->device.createPipelineLayout(&layout_info, nullptr, &layout) == vk::Result::eSuccess, "no layout");
      {
        Buffer some(*graphics, scheduler, MemoryUsage::DeviceLocal, 0, AllFlags, 256);
        const vk::DescriptorBufferInfo info{some.Handle(), 0, 256};
        vk::WriteDescriptorSet write{};
        write.descriptorCount = 1;
        write.descriptorType = vk::DescriptorType::eStorageBuffer;
        write.pBufferInfo = &info;
        for (const bool compute : {false, true}) {
          const auto point = compute ? vk::PipelineBindPoint::eCompute : vk::PipelineBindPoint::eGraphics;
          wrong(compute ? "place of a compute step" : "place of a draw", compute,
                [&] { scheduler.Current().Handle().pushDescriptorSetKHR(point, layout, 0, 1, &write); },
                [&] { // (Sent again from now on.)
                  t_engine_sets++;
                },
                {DescriptorHeap::DiffPlace}, compute ? "place: a classic set was used since the last compute step's were sent (" : "place: a classic set was used since the last draw's were sent (");
        }
        // Another buffer bound as the ring than the one that the sets are in.
        wrong("ring", false, [&] { DescriptorHeap::NoteRingBound(scheduler.Current().Handle(), 0x1000); },
              [&] { scheduler.Current().GetGraphicsState().db_bound_cmd = VK_NULL_HANDLE; }, {DescriptorHeap::DiffPlace}, "place: another ring is bound (");
        scheduler.Finish();
      }
      graphics->device.destroyPipelineLayout(layout);
      graphics->device.destroyDescriptorSetLayout(set_layout);
      // The line, and the line of sums.
      const auto diffs = Access::Differences(heap);
      const auto verified = Access::Verified(heap);
      heap.MaybePrintDescriptorBufferStats(true);
      const auto lines = log.Lines();
      const auto tail = " verify-diff=" + std::to_string(Sum(diffs)) + "/" + std::to_string(verified) + " | diff: buffer=" +
                        std::to_string(diffs[0]) + " picture=" + std::to_string(diffs[1]) + " sampler=" + std::to_string(diffs[2]) + " place=" + std::to_string(diffs[3]) +
                        " cache=" + std::to_string(diffs[4]);
      if (lines.size() < 2 || !lines[lines.size() - 2].starts_with("descriptor-buffer: blocks=") || !lines[lines.size() - 2].ends_with(tail) ||
          !lines.back().starts_with("descriptor-buffer: all heaps=")) {
        fail("line", "wanted" + tail);
      }
      const auto last = lines.back();
      (void)log.End();
      std::printf("%s\n", last.c_str());
    }
  }
  EndTestContext(graphics);
  std::printf("[gpu]     %-32s ok%s\n", name, checked ? " (7 wrong things found)" : "");
}

// Programs, pictures and buffers that take the place of others.
void CheckHitPrograms(VulkanHarness &vulkan) {
  constexpr const char *name = "DrawTemplateReuse";
  using Scene = DrawTemplateScene;
  using Access = DrawTemplateTestAccess;
  auto graphics = std::make_unique<GraphicContext>();
  vulkan.OwnContext(*graphics);
  {
    Scene scene(*graphics);
    auto &book = DrawTemplateCounts::TheBook();
    const auto hit = [&] { return book.TakeLine({}).find(" hits=1/1 ") != std::string::npos; };
    // Shaders that differ in the blue that they write alone. One has a template; then it gets so many variants (its buffer's
    // stride differs) that their list moves; the next new shader's list comes to where the old one was.
    static std::array<std::vector<u32>, 40> codes;
    for (size_t i = 0; i < codes.size(); i++) {
      auto &code = codes[i];
      code.clear();
      AppendVMovLiteral(&code, 20, 0x3f000000u);
      AppendVMovLiteral(&code, 21, 0x3f000000u);
      AppendVMovU32(&code, 30, 0);
      code.insert(code.end(), {EncodeMimg0(0x27, 1), EncodeMimg1(0, 20, 0, 2), EncodeMubuf0(0x0c), EncodeMubuf1(1, 3, 30)});
      AppendVMovLiteral(&code, 2, std::bit_cast<u32>(1000.0f + static_cast<float>(i)));
      AppendVMovLiteral(&code, 3, 0x3f800000u);
      code.insert(code.end(), {EncodeExp0(0x00, 0xf, false), EncodeExp1(0, 1, 2, 3), EncodeExp0(0x03, 0xf), EncodeExp1(0, 1, 2, 3)});
      AppendEnd(&code);
      ShaderMapUserData(reinterpret_cast<uint64_t>(code.data()),
                        {.type = Prospero::ShaderBinaryType::kPs, .code_size_bytes = static_cast<uint32_t>(code.size() * sizeof(u32))});
    }
    const auto stride = [&](uint32_t bytes) {
      const std::array<u32, 4> words{static_cast<u32>(Scene::Constants), static_cast<u32>(Scene::Constants >> 32u) | (bytes << 16u), 8,
                                     DstSel(4, 5, 6, 7) | (static_cast<u32>(Prospero::BufferFormat::k32Float) << 12u)};
      for (u32 i = 0; i < 4; i++) {
        scene.shaders.SetPsUserSgpr(12 + i, words[i], HW::UserSgprType::Vsharp);
      }
    };
    const auto shader = [&](size_t i) { scene.shaders.SetPsShaderBase(reinterpret_cast<uint64_t>(codes[i].data())); };
    const auto handed_out = g_reused_memory.handed_out;
    uint32_t tried = 0;
    for (size_t i = 0; i + 4 <= codes.size(); i += 4) {
      shader(i);
      stride(4);
      for (int n = 0; n < 3; n++) {
        scene.Frame();
        scene.Draw();
      }
      (void)book.TakeLine({});
      scene.Draw();
      Require(name, "program", hit(), "the first shader has no template");
      g_reuse_memory = true;
      for (uint32_t bytes = 8; bytes <= 40; bytes += 4) {
        stride(bytes);
        scene.Draw();
      }
      stride(4);
      for (size_t k = 1; k < 4; k++) {
        (void)book.TakeLine({});
        shader(i + k);
        scene.Draw(); // a new shader's first draw
        const bool was_hit = hit();
        const auto blue = scene.Middle(vulkan)[2];
        tried++;
        Require(name, "program", !was_hit && blue == 1000.0f + static_cast<float>(i + k),
                "shader " + std::to_string(i + k) + (was_hit ? " got another one's stored draw: " : ": ") + std::to_string(blue));
      }
      g_reuse_memory = false;
    }
#if defined(KYTY_TEST_REUSED_MEMORY)
    Require(name, "program", g_reused_memory.handed_out > handed_out, "no memory was used again");
#endif
    std::printf("[gpu]     %-32s %u new shaders, %llu blocks of memory used again\n", name, tried,
                static_cast<unsigned long long>(g_reused_memory.handed_out - handed_out));

    // A picture and a buffer that go away while their template is there, and others at the same guest address, which may get
    // the same handles from the driver. The bytes are new each time, so an old view, buffer or descriptor shows.
    scene.Pixel(Scene::Second::None);
    scene.Frame();
    constexpr uint64_t picture = Scene::Base + 0xc0000, buffer = Scene::Base + 0xd0000;
    auto &textures = scene.context.GetTextureCache();
    std::map<uint64_t, uint32_t> views;
    std::set<uint64_t> numbers;
    uint32_t hits = 0, rounds = 0;
    for (uint32_t i = 0; i < 40; i++) {
      const auto red = static_cast<float>(i + 1), green = static_cast<float>(i + 101);
      if (i != 0) { // The game gives the memory back and takes it again.
        if (i % 4u == 3) {
          scene.scheduler.Finish(); // (Then the card is done with the old ones, and they are really gone.)
        }
        scene.context.UnmapMemory(picture, 0x20000);
        scene.context.MapMemory(picture, 0x20000);
      }
      std::fill_n(reinterpret_cast<float *>(picture), 8 * 64, red);
      std::fill_n(reinterpret_cast<float *>(buffer), 0x3000, green);
      scene.Picture(picture);
      scene.Buffer(12, buffer, 0x3000);
      for (uint32_t n = 0; n < 4; n++) {
        scene.Frame();
        scene.Word(static_cast<float>(n));
        (void)book.TakeLine({});
        scene.Draw();
        hits += hit();
        const auto seen = scene.Middle(vulkan);
        Require(name, "picture and buffer", seen == std::array<float, 4>{red, green, static_cast<float>(n), 1.0f},
                "round " + std::to_string(i) + ", draw " + std::to_string(n) + ": " + std::to_string(seen[0]) + ", " + std::to_string(seen[1]) +
                    " in place of " + std::to_string(red) + ", " + std::to_string(green));
      }
      const auto *payload = Access::Last(scene.executor);
      Require(name, "picture and buffer", payload != nullptr, "no template");
      const auto &image = payload->stages[1].images[0];
      views[reinterpret_cast<uint64_t>(static_cast<VkImageView>(image.view))]++;
      numbers.insert((uint64_t{image.bound_id.generation} << 32u) | image.bound_id.index);
      rounds++;
    }
    Require(name, "picture and buffer", numbers.size() == rounds && hits >= rounds, std::to_string(numbers.size()) + " pictures, " + std::to_string(hits) + " hits");
    std::printf("[gpu]     %-32s %u pictures and buffers one after the other, %zu handles of views, %u hits\n", name, rounds, views.size(), hits);
    if (views.size() == rounds) { // (The validation layer gives out names of its own, for one.)
      std::printf("[gpu]     %-32s this driver has not used a handle again, so that part shows nothing here\n", name);
    }
  }
  EndTestContext(graphics);
}

// A shader reads the bytes of a picture of the same draw through a typed buffer: the engine copies the picture into the buffer
// first, which changes its layout. The picture is a target of the draw, or one that the vertex shader reads.
void CheckHitLayouts(VulkanHarness &vulkan) {
  constexpr const char *name = "DrawTemplateLayouts";
  using Scene = DrawTemplateScene;
  using Access = DrawTemplateTestAccess;
  auto graphics = std::make_unique<GraphicContext>();
  vulkan.OwnContext(*graphics);
  {
    Scene scene(*graphics);
    auto &book = DrawTemplateCounts::TheBook();
    auto &textures = scene.context.GetTextureCache();
    // Green is the first value of a typed buffer (s12 to s15).
    static std::vector<u32> pixel, vertex;
    pixel.clear();
    AppendVMovLiteral(&pixel, 20, 0x3f000000u);
    AppendVMovLiteral(&pixel, 21, 0x3f000000u);
    AppendVMovU32(&pixel, 30, 0);
    pixel.insert(pixel.end(), {EncodeMimg0(0x27, 1), EncodeMimg1(0, 20, 0, 2), EncodeMubuf0(0x00), EncodeMubuf1(1, 3, 30), EncodeVop1(0x01, 2, 20)});
    AppendVMovLiteral(&pixel, 3, 0x3f800000u);
    pixel.insert(pixel.end(), {EncodeExp0(0x00, 0xf, false), EncodeExp1(0, 1, 2, 3), EncodeExp0(0x03, 0xf), EncodeExp1(0, 1, 2, 3)});
    AppendEnd(&pixel);
    ShaderMapUserData(reinterpret_cast<uint64_t>(pixel.data()),
                      {.type = Prospero::ShaderBinaryType::kPs, .code_size_bytes = static_cast<uint32_t>(pixel.size() * sizeof(u32))});
    // The scene's vertex shader with a picture in s16 to s23: its texel 0, 0 is added to the depth.
    static ShaderUserData user_data{};
    vertex = {EncodeMubuf0(0x0d, 0, true, false), EncodeMubuf1(0, 2, 5), EncodeVop1(0x01, 4, 12)};
    AppendVMovU32(&vertex, 20, 0);
    AppendVMovU32(&vertex, 21, 0);
    vertex.insert(vertex.end(), {EncodeMimg0(0x00, 1), EncodeMimg1(8, 20, 4, 0), EncodeVop2(0x03, 4, Vgpr(4), 8)});
    AppendVMovLiteral(&vertex, 6, 0x3f800000u);
    vertex.insert(vertex.end(), {EncodeExp0(0x0c, 0xf), EncodeExp1(0, 1, 4, 6), EncodeExp0(0x20, 0xf), EncodeExp1(0, 1, 4, 6)});
    AppendEnd(&vertex);
    ShaderMapUserData(reinterpret_cast<uint64_t>(vertex.data()),
                      {.type = Prospero::ShaderBinaryType::kGs, .user_data = &user_data, .code_size_bytes = static_cast<uint32_t>(vertex.size() * sizeof(u32))});

    // The other target gets a picture that the vertex shader reads later: red 0.25.
    auto &registers = scene.registers;
    registers.SetColorBase(0, {.addr = Scene::OtherTarget});
    scene.Wrote(true);
    scene.Draw();
    const auto other = Access::Targets(scene.executor)[0];
    registers.SetColorBase(0, {.addr = Scene::Base + 0x10000});
    scene.Wrote(true);
    uint32_t hits = 0;
    const auto layouts = [&](const char *step, uint64_t buffer, ImageId id, const std::function<float(uint32_t)> &green) {
      scene.Buffer(12, buffer, 0x1800); // (More than the engine binds as a copy of the game's own memory.)
      std::optional<vk::ImageLayout> normal;
      Access::Forget(scene.executor);
      for (uint32_t i = 0; i < 8; i++) {
        scene.Frame();
        scene.Word(static_cast<float>(i + 1));
        if (i == 6) { // The normal way once more, behind hits.
          Access::Forget(scene.executor);
        }
        (void)book.TakeLine({});
        scene.Draw();
        const bool hit = book.TakeLine({}).find(" hits=1/1 ") != std::string::npos;
        hits += hit;
        const auto &targets = Access::Targets(scene.executor);
        const auto &image = textures.GetImage(id ? id : targets[1]);
        const auto layout = image.backing.state.layout;
        if (!normal) {
          Require(name, step, !hit, "the first draw is a hit");
          normal = layout;
        }
        Require(name, step, hit == (i == 2 || i == 3 || i == 4 || i == 5), std::string(hit ? "a hit" : "no hit") + " in draw " + std::to_string(i));
        Require(name, step, layout == *normal, (hit ? "behind a hit " : "behind a normal draw ") + vk::to_string(layout) + ", behind the first draw " + vk::to_string(*normal));
        if (i % 2u == 1) { // (Reading a target back changes its layout, too: so every other draw comes without it.)
          const auto seen = scene.Middle(vulkan);
          Require(name, step, seen == std::array<float, 4>{0.25f, green(i), static_cast<float>(i + 1), 1.0f},
                  "draw " + std::to_string(i) + ": red " + std::to_string(seen[0]) + " blue " + std::to_string(seen[2]) + " green " + std::to_string(seen[1]) + " in place of " + std::to_string(green(i)));
        }
      }
      std::printf("[gpu]     %-32s %s: %s behind hits and behind normal draws\n", name, step, vk::to_string(*normal).c_str());
    };
    scene.shaders.SetPsShaderBase(reinterpret_cast<uint64_t>(pixel.data()));
    // Texel 0, 0 of the second target, red: 0.25 in every picture before.
    layouts("a target of the draw", Scene::Base + 0x18000, {}, [](uint32_t) { return 0.25f; });

    scene.shaders.SetEsShaderBase(reinterpret_cast<uint64_t>(vertex.data()));
    scene.shaders.SetGsShaderResource2({.user_sgpr = 16});
    const auto words = Scene::PictureWords(Scene::OtherTarget, 0, Scene::Extent - 1, true);
    for (u32 i = 0; i < 8; i++) {
      scene.shaders.SetGsUserSgpr(8 + i, words[i], HW::UserSgprType::Unknown);
    }
    scene.Height(0.25f);
    layouts("a picture of the vertex shader", Scene::OtherTarget, other, [](uint32_t) { return 0.25f; });
    const auto depth = vulkan.ReadCachedTexel(name, scene.context, Access::Targets(scene.executor)[2], {}, {1, 1, 1});
    Require(name, "a picture of the vertex shader", std::bit_cast<float>(depth[0]) > 0.25f, "the vertex shader has not read its picture");
    Require(name, "hits", hits == 8, std::to_string(hits));
  }
  EndTestContext(graphics);
  std::printf("[gpu]     %-32s ok\n", name);
}

// The same few frames with templates and without one: passes into a depth target alone, as shadow maps and depth passes are, and
// a color pass behind them that draws only where the depth is the one of such a pass. Every value of depth, stencil and color
// has to be the same. (--draw-template-depth-only; with --draw-template-depth-check-only the check mode is on.)
enum class DepthPass { PixelShaderNotUsed, NoPixelShader, AlphaTest };
struct DepthPassResult {
  std::vector<std::vector<u32>> frames; // of each: depth, stencil, color
  std::vector<u32> states;              // the depth target behind each draw
  uint32_t draws = 0, hits = 0;         // into the depth target alone
  uint32_t color_hits = 0;
};

// `htile`: the depth targets have HTILE. The first one is cleared by the fill of its HTILE, once in front of the pass and once in
// the middle of it, the second one by the register that clears; else a draw covers them.
DepthPassResult PlayDepthPasses(VulkanHarness &vulkan, DepthPass kind, bool templates, bool htile) {
  constexpr const char *name = "DrawTemplateDepth";
  using Scene = DrawTemplateScene;
  using Access = DrawTemplateTestAccess;
  DepthPassResult result;
  auto graphics = std::make_unique<GraphicContext>();
  vulkan.OwnContext(*graphics);
  {
    Scene scene(*graphics);
    auto &registers = scene.registers;
    auto &book = DrawTemplateCounts::TheBook();
    // Alpha test: a pixel stays where its column (v2) is less than 16 times the sum of a picture, a buffer and the user word.
    // It has no color.
    static std::vector<u32> alpha;
    if (alpha.empty()) {
      AppendVMovLiteral(&alpha, 20, 0x3f000000u);
      AppendVMovLiteral(&alpha, 21, 0x3f000000u);
      AppendVMovU32(&alpha, 30, 0);
      AppendVMovLiteral(&alpha, 7, 0x41800000u);
      alpha.insert(alpha.end(), {EncodeMimg0(0x27, 1), EncodeMimg1(4, 20, 0, 2), EncodeMubuf0(0x0c), EncodeMubuf1(5, 3, 30),
                                 EncodeVop2(0x03, 6, Vgpr(4), 5), EncodeVop2(0x03, 6, 20, 6), EncodeVop2(0x08, 6, Vgpr(7), 6),
                                 EncodeVopc(0x14, Vgpr(6), 2), EncodeExp0(0x09, 0, true, false, true), EncodeExp1(0, 0, 0, 0)});
      AppendEnd(&alpha);
      ShaderMapUserData(reinterpret_cast<uint64_t>(alpha.data()),
                        {.type = Prospero::ShaderBinaryType::kPs, .code_size_bytes = static_cast<uint32_t>(alpha.size() * sizeof(u32))});
    }
    constexpr auto add = static_cast<uint8_t>(Prospero::StencilOp::kAddWrap), zero = static_cast<uint8_t>(Prospero::StencilOp::kZero),
                   keep = static_cast<uint8_t>(Prospero::StencilOp::kKeep);
    registers.SetStencilMask({0, 0xff, 0xff, 1, 0, 0xff, 0xff, 1});
    const auto offset = registers.GetPolyOffset();
    const auto draw = [&](uint32_t key, bool color, vk::CompareOp compare, bool write, uint8_t stencil, uint64_t corners, float height, float word) {
      HW::DepthControl control{};
      control.z_enable = true;
      control.z_write_enable = write;
      control.zfunc = static_cast<uint8_t>(compare);
      control.stencilfunc = control.stencilfunc_bf = static_cast<uint8_t>(vk::CompareOp::eAlways);
      control.stencil_enable = control.backface_enable = true;
      registers.SetDepthControl(control);
      registers.SetStencilControl({stencil, stencil, stencil, stencil, stencil, stencil});
      registers.SetRenderTargetMask(color ? 0xf00f : 0);
      registers.SetShaderMask(color ? 0xf00f : 0);
      const bool test = !color && kind == DepthPass::AlphaTest;
      registers.SetDepthShaderControl({.shader_kill_enable = test});
      registers.SetPsInputEna(test ? 0x102 : 2);
      registers.SetPsInputAddr(test ? 0x102 : 2);
      scene.Pixel(Scene::Second::None);
      if (!color && kind != DepthPass::PixelShaderNotUsed) {
        scene.shaders.SetPsShaderBase(kind == DepthPass::AlphaTest ? reinterpret_cast<uint64_t>(alpha.data()) : 0);
      }
      scene.Corners(corners);
      scene.Height(height);
      scene.Word(word);
      scene.Key(50000 + key + (registers.GetDepthClearValue() == 0.75f ? 100 : 0)); // (Another register, so another key.)
      if (!templates) {
        Access::Forget(scene.executor);
      }
      (void)book.TakeLine({});
      scene.Draw();
      const bool hit = book.TakeLine({}).find(" hits=1/1 ") != std::string::npos;
      Require(name, "normal way", templates || !hit, "a hit without a template");
      if (!color) { // What the engine knows of the target behind this very draw: its layout, what the next bind does to it.
        const auto &target = scene.context.GetTextureCache().GetImage(TextureCacheTestAccess::FindImages(scene.context.GetTextureCache(), scene.depth_address, 0x1000, false)[0]);
        result.states.push_back(static_cast<u32>(target.backing.state.layout));
        result.states.push_back(static_cast<u32>(static_cast<VkAccessFlags2>(target.backing.state.access_mask)));
        result.states.push_back(std::bit_cast<u32>(target.htile_clear_value));
      }
      result.draws += color ? 0u : 1u;
      (color ? result.color_hits : result.hits) += hit ? 1u : 0u;
    };
    const auto scissor = [&](int from, int to) { registers.SetViewportScissor(0, from, from, to, to, false); };
    const auto viewport = [&](float scale, float at) { registers.SetViewportScaleOffset(0, scale, at, scale, at, 0.5f, 0.5f); };
    constexpr uint64_t whole = Scene::Base + 0x34000;
    constexpr uint32_t side = Scene::Extent;
    scene.Buffer(12, Scene::Constants, 4); // 0.5
    scene.htile = htile;
    for (uint32_t frame = 0; frame < 8; frame++) {
      scene.Frame();
      const float moved = static_cast<float>(frame) / 64.0f; // what moves in a game: user data, no register
      using Compare = vk::CompareOp;
      for (const bool second : {false, true}) { // two maps, one behind the other
        scene.DepthTarget(second);
        const uint32_t map = second ? 10 : 0; // (Other registers, so another key.)
        const auto clear = [&](float value) {
          if (!htile) {
            draw(map + 0, false, Compare::eAlways, true, zero, whole, 0.9f, 10); // all of it, as a clear is
          } else if (!second) {
            registers.SetDepthClearValue(value);
            (void)scene.context.GetTextureCache().ClearMeta(scene.HtileAddress(false), true); // the game's fill
          } else {
            registers.SetDepthClearValue(value);
            registers.SetRenderControl({.depth_clear_enable = true, .stencil_clear_enable = true});
            draw(map + 0, false, Compare::eAlways, true, zero, whole, 0.9f, 10);
            registers.SetRenderControl({});
          }
        };
        clear(1.0f);
        draw(map + 1, false, Compare::eLess, true, add, Scene::SmallCorners, 0.5f + moved, -0.5f + moved);
        scissor(6, 25);
        draw(map + 2, false, Compare::eLess, true, add, whole, 0.4f - moved, -0.25f);
        scissor(0, side);
        viewport(8, 20);
        auto pushed = offset;
        pushed.front_offset = pushed.back_offset = 4096;
        registers.SetPolyOffset(pushed);
        draw(map + 3, false, Compare::eLess, true, add, whole, 0.3f + moved, 0.5f);
        registers.SetPolyOffset(offset);
        viewport(16, 16);
        if (htile && frame % 3 == 2) {
          clear(0.75f); // in the middle: all before it is gone
        }
        draw(map + 4, false, Compare::eLessOrEqual, false, add, whole, 0.45f, 0.1f); // the stencil alone
      }
      scene.DepthTarget(false);
      draw(5, true, Compare::eAlways, false, keep, whole, 0, 0); // the color pass: blue 0, then only where the depth is that of draw 1
      draw(6, true, Compare::eEqual, false, keep, Scene::SmallCorners, 0.5f + moved, static_cast<float>(frame + 1));
      scene.AnyPicture(Scene::Base + 0x80000, static_cast<uint32_t>(Prospero::TileMode::kDepth), side - 1);
      scissor(24, side); // in a corner, red: the second map's depth, read in the frame that made it, as a shadow map is
      draw(7, true, Compare::eAlways, false, keep, whole, 0, 0);
      scissor(0, side);
      scene.Picture(Scene::Texture);
      auto &seen = result.frames.emplace_back();
      const auto targets = Access::Targets(scene.executor);
      const auto add_plane = [&](ImageId id, bool stencil) {
        const auto pixels = vulkan.ReadCachedTexel(name, scene.context, id, {}, {side, side, 1}, 0, 0, stencil);
        seen.insert(seen.end(), pixels.begin(), pixels.end());
      };
      add_plane(targets[2], false);
      add_plane(targets[2], true);
      add_plane(targets[0], false);
      const auto maps = TextureCacheTestAccess::FindImages(scene.context.GetTextureCache(), Scene::Base + 0x80000, 0x1000, false);
      Require(name, "second map", maps.size() == 1, std::to_string(maps.size()) + " pictures");
      const auto map_depth = vulkan.ReadCachedTexel(name, scene.context, maps[0], {static_cast<int>(side / 2), static_cast<int>(side / 2), 0});
      const auto red = seen[side * side + side * side / 4 + 4 * (28 * side + 28)];
      Require(name, "second map", red == map_depth[0], "the color pass does not see it: " + std::to_string(std::bit_cast<float>(red)) + " in place of " +
                                                          std::to_string(std::bit_cast<float>(map_depth[0])));
      add_plane(maps[0], false);
      add_plane(maps[0], true);
    }
  }
  EndTestContext(graphics);
  return result;
}

} // namespace

void CheckDepthPasses(VulkanHarness &vulkan, bool check) {
  constexpr const char *name = "DrawTemplateDepth";
  std::string wrong;
  for (const auto &[kind, what] : {std::pair{DepthPass::PixelShaderNotUsed, "a pixel shader that is not used"}, std::pair{DepthPass::NoPixelShader, "no pixel shader"},
                                   std::pair{DepthPass::AlphaTest, "a pixel shader with an alpha test"}}) {
   for (const bool htile : {false, true}) {
    const auto wanted = PlayDepthPasses(vulkan, kind, false, htile);
    const auto seen = PlayDepthPasses(vulkan, kind, true, htile);
    const auto case_name = std::string(what) + (htile ? ", HTILE" : "");
    Require(name, what, wanted.states.size() == seen.states.size(), "numbers of draws");
    size_t states = 0;
    for (size_t i = 0; i < wanted.states.size(); i++) {
      states += wanted.states[i] != seen.states[i];
    }
    // The scene has to show each of its draws: depths and stencil counts of all of them.
    std::set<u32> depths, stencils;
    constexpr size_t plane = size_t{DrawTemplateScene::Extent} * DrawTemplateScene::Extent;
    for (size_t i = 0; i < plane; i++) {
      depths.insert(wanted.frames.back()[i]);
    }
    for (size_t i = plane; i < plane + plane / 4; i++) {
      stencils.insert(wanted.frames.back()[i]);
    }
    Require(name, what, depths.size() >= (htile ? 2 : 4) && stencils.size() >= 2, std::to_string(depths.size()) + " depths, " + std::to_string(stencils.size()) + " groups of stencil values");
    size_t differ = 0;
    std::string first;
    for (size_t frame = 0; frame < wanted.frames.size(); frame++) {
      Require(name, what, wanted.frames[frame].size() == seen.frames[frame].size(), "sizes");
      for (size_t i = 0; i < wanted.frames[frame].size(); i++) {
        if (wanted.frames[frame][i] != seen.frames[frame][i] && differ++ == 0) {
          first = "frame " + std::to_string(frame) + ", value " + std::to_string(i);
        }
      }
    }
    std::printf("[gpu]     %-32s %s: %u draws, %u of them hits; %u hits in the color pass; %zu states of the target and %zu values differ%s%s\n", name,
                case_name.c_str(), seen.draws, seen.hits, seen.color_hits, states, differ, differ != 0 ? ", first: " : "", first.c_str());
    if (differ != 0 || states != 0) {
      wrong += std::string(wrong.empty() ? "" : "; ") + case_name + ": " + std::to_string(states) + " states and " + std::to_string(differ) + " values differ, first: " + first;
    }
    Require(name, what, seen.color_hits >= (htile ? 6 : 10), "the color pass has no templates");
    Require(name, what, seen.hits >= (htile ? 35 : 60), std::to_string(seen.hits) + " of the draws into a depth target alone are hits");
   }
  }
  std::printf("[gpu]     %-32s %lld hits without an end\n", name, static_cast<long long>(HitsWithoutEnd(DrawTemplateCounts::TheBook().TakeLine({}))));
  Require(name, "depth passes", wrong.empty(), wrong);
  const auto line = DrawTemplateCounts::TheBook().TakeLine({});
  Require(name, "check mode", !check || (line.find(" verify-diff=0/") != std::string::npos && line.find(" verify-diff=0/0 ") == std::string::npos), line);
  std::printf("[gpu]     %-32s ok\n", name);
}

} // namespace Libs::Graphics
