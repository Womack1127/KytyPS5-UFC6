// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// shader_recompiler_compute_tests --frame-census-only: a frame that KYTY_GT_WHERE takes apart (frameCensus.h) with the engine's own draws and
// compute steps on a real driver (Mesa's software card will do), and its lines. Draws of the normal way and of a stored template, with and without
// an index buffer; steps with groups from the packet, from memory, and with their size in threads (made at once and postponed). The draws
// of workers are looked at in CheckDrawTemplateFork (DrawTemplateGpuTests.inc), whose scene this uses.
#include "common/debugCounters.h"
#include "graphics/host_gpu/renderer/crowd.h"
#include "graphics/host_gpu/renderer/frameCensus.h"

namespace Libs::Graphics {

void CheckFrameCensus(VulkanHarness &vulkan) {
  constexpr const char *name = "FrameCensus";
  using Scene = DrawTemplateScene;
  auto graphics = std::make_unique<GraphicContext>();
  vulkan.OwnContext(*graphics);
  {
    Scene scene(*graphics);
    auto &scheduler = scene.scheduler;
    // (The templates' key: the same registers have the same name in each frame.)
    uint32_t place = 0, no_color = 0, tested = 1, cleared = 0;
    const auto key = [&] { scene.Key(0x10000000u | place | no_color << 16u | tested << 17u | cleared << 18u); };
    const auto viewport = [&](uint32_t x, uint32_t size) {
      const auto half = static_cast<float>(size) / 2;
      scene.registers.SetViewportScaleOffset(0, half, static_cast<float>(x) + half, -half, half, 0.5f, 0.5f);
      place = x << 8u | size;
      key();
    };
    const auto draw = [&](uint32_t copies, uint32_t count) {
      auto args = scene.Args();
      args.instance_count = copies;
      for (uint32_t i = 0; i < count; i++) {
        DrawTemplateTestAccess::Draw(scene.executor, scheduler.Current(), args);
      }
    };
    const auto depth_only = [&](bool on) {
      scene.registers.SetRenderTargetMask(on ? 0 : 0xf00f);
      scene.registers.SetShaderMask(on ? 0 : 0xf00f);
      no_color = on ? 1 : 0;
      key();
    };
    const auto test = [&](bool on) {
      HW::DepthControl control{};
      control.z_enable = control.z_write_enable = on;
      control.zfunc = static_cast<uint8_t>(vk::CompareOp::eAlways);
      scene.registers.SetDepthControl(control);
      tested = on ? 1 : 0;
      key();
    };
    const auto clear = [&](bool on) {
      HW::RenderControl control{};
      control.depth_clear_enable = on;
      scene.registers.SetRenderControl(control);
      cleared = on ? 1 : 0;
      key();
    };
    constexpr uint64_t arguments = Scene::Base + 0xb0000, threads = Scene::Base + 0xb1000;
    const std::array<uint32_t, 3> groups{2, 1, 1}, count{64, 1, 1};
    std::memcpy(reinterpret_cast<void *>(arguments), groups.data(), sizeof(groups));
    std::memcpy(reinterpret_cast<void *>(threads), count.data(), sizeof(count));
    const auto indirect = [&](uint64_t address, uint32_t mode) {
      scene.ComputeRegisters(1.0f);
      Require(name, "step from memory", scene.executor.DispatchIndirect(0, scheduler.Current(), address, 0x41u | mode, false, false), "not made");
    };
    const auto draw_auto = [&] {
      DrawTemplateTestAccess::DrawAuto(scene.executor, scheduler.Current(), {.vertex_count = 3, .instance_count = 1});
    };
    // The same frame, over and over: its first ones store templates, the last two are looked at. One of them is taken.
    const auto frame = [&] {
      depth_only(true); // Two maps next to each other, the first one in two goes.
      test(true);
      viewport(0, 16);
      draw(2, 3);
      viewport(16, 16);
      draw(1, 2);
      viewport(0, 16);
      draw(1, 1);
      scene.Compute(1.0f); // Behind it the second map goes on, and then that target is cleared and has another map.
      viewport(16, 16);
      draw(1, 1);
      clear(true);
      draw(1, 1);
      clear(false);
      draw(1, 1);
      viewport(0, Scene::Extent);
      depth_only(false);
      draw(4, 5); // Two color targets, and depth.
      indirect(arguments, 0);
      indirect(threads, Pm4::COMPUTE_DISPATCH_INITIATOR_USE_THREAD_DIMENSIONS);
      indirect(threads, Pm4::COMPUTE_DISPATCH_INITIATOR_USE_THREAD_DIMENSIONS);
      draw(1, 1);  // Three vertices, one copy.
      draw_auto(); // The same without an index buffer.
      test(false);
      draw(3, 2);
      scheduler.Finish(); // (What was postponed is recorded, too.)
      const auto draws = Common::DebugCounters::Get(Common::DebugCounters::Counter::Draws);
      const auto steps = Common::DebugCounters::Get(Common::DebugCounters::Counter::Dispatches);
      scene.context.TickFrame();
      return std::pair{draws, steps};
    };
    uint32_t taken = 0;
    std::string text;
    const auto look = [&] {
      return FrameCensus::g_census.Take([&](const FrameCensus::Frame &got) {
        taken++;
        text = FrameCensus::Lines(got, Crowd::IsCrowd);
        for (const auto &one : got.list.Draws()) {
          Require(name, "a draw", one.vertex != 0 && one.pipeline != 0 && (one.depth != 0) == one.tested && one.width == Scene::Extent && one.height == Scene::Extent,
                  "something is missing: " + text);
          Require(name, "a pixel shader", (one.pixel != 0) == (one.colors != 0), "a depth pass with one, or a color pass without");
        }
      });
    };
    for (uint32_t i = 0; i < 4; i++) {
      (void)frame();
      Require(name, "nobody asked", !FrameCensus::Taking() && !look(), "a frame was taken");
    }
    Require(name, "asked", FrameCensus::g_census.Want(0), "a frame is on its way");
    FrameCensus::g_census.TakeAny();
    (void)frame();
    Require(name, "begins at a flip", FrameCensus::Taking(), "it does not begin");
    (void)DrawTemplateCounts::TheBook().TakeLine({});
    (void)frame();
    const auto stored = DrawTemplateCounts::TheBook().TakeLine({});
    Require(name, "ends at the next", !FrameCensus::Taking() && look(), "it does not end");
    (void)frame();
    Require(name, "one frame", !look() && taken == 1, "a second frame");
    Require(name, "templates", LineNumber(stored, "hits=") >= 4, "no draw of a template in the frame: " + stored);
    std::printf("%s", text.c_str());
    // Shaders have other numbers when the test's code changes: they are taken out, all others are known.
    std::string plain;
    for (size_t i = 0; i < text.size(); i++) {
      size_t digits = 0;
      while (i + digits < text.size() && std::isxdigit(static_cast<unsigned char>(text[i + digits])) != 0) {
        digits++;
      }
      if (digits == 7) {
        plain += "#";
        i += 6;
      } else {
        plain += text[i];
      }
    }
    const std::string wanted =
        "gt-frame: draws=18/18 steps=4/4 passes=7 indices=120 indirect=0 instanced=10/32 vertex=0 pipes=";
    Require(name, "first line", plain.starts_with(wanted), plain + "wanted: " + wanted);
    for (const char *part :
         {" targets=3 | shadow=3/5/9/36 scene=1/1/5/60 screen=1/1/2/6 ui=1/1/2/18 | crowd=0/0/0\n",
          "\ngt-frame-passes: shadow 32x32:16x16=3/5/9 | scene 32x32x2=1/1/5 | screen 32x32x2=1/1/2 | ui 32x32x2=1/1/2\n",
          "\ngt-frame-shaders: kinds=4 | shadow-#=9/12 scene-#-#=5/20 screen-#-#=2 ui-#-#=2/6\n",
          "\ngt-frame-steps: kinds=1 groups=1 | #=4/3/1\n"}) {
      Require(name, "lines", plain.find(part) != std::string::npos, plain + "wanted: " + part);
    }
    // What it costs a draw: the same draws in a frame that is taken and in one that is not, in turn; the quickest of each.
    std::array<double, 2> best{1e9, 1e9};
    for (uint32_t i = 0; i < 40; i++) {
      Require(name, "asked", FrameCensus::g_census.Want(0), "a frame is on its way");
      if (i % 2u == 1) {
        FrameCensus::g_census.TakeAny();
      }
      scene.context.TickFrame();
      Require(name, "cost", FrameCensus::Taking() == (i % 2u == 1), "taken at the wrong time");
      draw(4, 10); // (Opens the pass.)
      const auto from = std::chrono::steady_clock::now();
      draw(4, 1000);
      const auto took = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - from).count() / 1000;
      best[i % 2u] = std::min(best[i % 2u], took);
      FrameCensus::g_census.Reset();
      scheduler.Finish();
    }
    std::printf("[gpu]     %-32s ok (a draw takes %.0f ns, in a frame that is taken apart %.0f ns)\n", name, best[0], best[1]);
  }
  while (CardMemory::GiveBackKept(graphics->allocator, {GiveBack::Most, 0}, UINT64_MAX).entries != 0) {
  }
  graphics->DestroyAllocator();
}

} // namespace Libs::Graphics
