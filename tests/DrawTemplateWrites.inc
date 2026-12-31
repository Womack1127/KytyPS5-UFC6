// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// --draw-template-writes-check-only, --draw-template-writes-fork-check-only: the game writes its memory while the check mode
// (KYTY_VERIFY_DRAW_TEMPLATE=1) looks at a draw. A hit that kept a buffer a moment before such a write was right, so the check
// has to stay quiet; a hit that keeps a buffer that was written before the draw has to be found all the same. First the write
// comes at the two places that matter (g_draw_template_game_writes), then from a thread of its own at any time.
// Included by ShaderRecompilerComputeTests.cpp behind DrawTemplateGpuTests.inc, whose scene and worker it uses.
#include <random>

namespace Libs::Graphics {

extern void (*g_draw_template_game_writes)(uint64_t address, uint64_t size); // renderDraw.cpp

namespace {

struct GameWrites {
  using Scene = DrawTemplateScene;
  // A small buffer, whose new bytes are bound as a copy; the large one around it brings its bytes to the card.
  static constexpr uint64_t Small = Scene::Large + 0x400, Around = Scene::Large;
  static constexpr uint32_t AroundRecords = 0x3000;
  enum class When { Never, BehindAnswer, BeforeNormalWay };

  static inline Scene *s_scene = nullptr;
  static inline std::atomic<When> s_when = When::Never;
  static inline std::atomic<bool> s_worker_only = false;
  static inline std::atomic<uint32_t> s_writes = 0, s_left = 0;

  // On the thread that checks the draw: a game thread writes just now.
  static void Now(uint64_t address, uint64_t size) {
    const auto when = s_when.load();
    if (when == When::Never || (address != 0) != (when == When::BehindAnswer) || s_worker_only.load() != (t_fork != nullptr)) {
      return;
    }
    if (address != 0 && (address < Around || address >= Around + 0x20000)) {
      return; // (Not the vertex shader's.)
    }
    if (s_left.load() == 0) {
      return;
    }
    s_left--;
    s_writes++;
    s_scene->Write(address != 0 ? address + size / 2u / 4u * 4u : Small, static_cast<float>(s_writes.load()));
  }
};

} // namespace

void CheckGameWrites(VulkanHarness &vulkan, bool fork) {
  const char *const name = fork ? "DrawTemplateWritesFork" : "DrawTemplateWrites";
  using namespace DrawTemplateCounts;
  using Scene = DrawTemplateScene;
  using When = GameWrites::When;
  auto graphics = std::make_unique<GraphicContext>();
  vulkan.OwnContext(*graphics);
  {
    Scene scene(*graphics, fork);
    auto &book = TheBook();
    auto &context = scene.context;
    auto &scheduler = scene.scheduler;
    GameWrites::s_scene = &scene;
    std::string story; // What was wrong; all steps are made first.
    uint32_t wrong_steps = 0;
    std::vector<std::string> printed;
    size_t read = 0;
    auto log = std::make_unique<LogCapture>("draw-template");
    const auto end = [&](const char *step, uint64_t at_least, uint64_t want_hits) {
      const auto line = book.TakeLine({});
      const auto lines = log->Lines();
      std::map<std::string, uint32_t> kinds;
      for (; read < lines.size(); read++) {
        const auto &text = lines[read];
        if (const auto at = text.find(" (tmpl="); text.find("verify-diff #") != text.npos && at != text.npos) {
          kinds[text.substr(text.find(": ") + 2, at - text.find(": ") - 2)]++;
        }
      }
      std::string list;
      for (const auto &[what, times] : kinds) {
        list += (list.empty() ? "" : ", ") + what + " x" + std::to_string(times);
      }
      // (verify-diff= counts since the program began; hits= since the last line, and the engine prints one of its own every 5 s.)
      static uint64_t before = 0, checked = 0;
      const auto now = LineNumber(line, "verify-diff=");
      const auto differ = now - std::exchange(before, now);
      const auto all = LineNumber(line, " verify-diff=" + std::to_string(now) + "/"), hits = all - std::exchange(checked, all);
      const auto by_workers = LineNumber(line, " mt=worker-hits:");
      const bool ok = (at_least == 0 ? differ == 0 : differ >= at_least && std::ranges::all_of(kinds, [](const auto &kind) {
                                                 return kind.first == "buf: pre-sync-kept-cpu-dirty" || kind.first == "buf: pre-sync-fast-cpu-dirty";
                                               })) &&
                      hits >= want_hits && (!fork || by_workers != 0 || want_hits > 1000);
      wrong_steps += ok ? 0u : 1u;
      story += std::string(ok ? "  " : "! ") + step + ": " + std::to_string(hits) + " hits, " + std::to_string(by_workers) + " of workers in the last line, " +
               std::to_string(GameWrites::s_writes.exchange(0)) + " writes, " + std::to_string(differ) + " differences" +
               (list.empty() ? "" : " (" + list + ")") + "\n" + (ok ? "" : line);
    };
    // Buffers of a draw.
    const auto around = [&] { // brings all bytes to the card
      scene.Buffer(12, GameWrites::Small, 4);
      scene.Buffer(16, GameWrites::Around, GameWrites::AroundRecords);
    };
    const auto small = [&](uint64_t offset = 0) { // no buffer of it needs an upload
      scene.Buffer(12, GameWrites::Small + offset, 4);
      scene.Buffer(16, Scene::Large + 0x10000, 0x1000);
    };
    scene.Pixel(Scene::Second::Reads);
    scene.Word(1);
    const auto settle = [&](const std::function<void()> &set) {
      for (uint32_t i = 0; i < 4; i++) {
        scene.Frame();
        set();
        scene.Draw();
        scene.Draw();
      }
    };

    std::array<ForkTestWorker, ForkLanes> workers;
    g_fork_test_workers = &workers;
    for (uint32_t i = 0; i < ForkLanes; i++) {
      workers[i].lane.index = i;
    }
    uint32_t worker_draws = 0, given_up = 0;
    // A worker makes `count` draws of the things that are set, on its lane, beside `own` draws of this thread (as CheckDrawTemplateFork).
    const auto window = [&](uint32_t count, uint32_t own) {
      EXIT_IF(!scheduler.ForkPossible() || !scheduler.Current().IsRendering());
      scheduler.PopPendingOperations(false);
      auto &worker = workers[0];
      worker.registers = scene.registers;
      worker.user_config = scene.user_config;
      worker.shaders = scene.shaders;
      worker.word = 5;
      worker.draws = count;
      (void)scheduler.PrepareForkCommand(0, worker.registers, worker.user_config, worker.shaders);
      DrawTemplateTestAccess::BeginLane(context.GetForkExecutor(0), scene.executor);
      g_fork_stop.store(false, std::memory_order_release);
      g_fork_test_quiesced = nullptr;
      context.GetMutex().Lock();
      worker.thread = std::thread([&] { worker.Run(scene); });
      t_fork_quiesce = &ForkTestQuiesce;
      for (uint32_t i = 0; i < own; i++) {
        scene.Draw();
      }
      t_fork_quiesce = nullptr;
      if (worker.thread.joinable()) {
        worker.thread.join();
      }
      context.GetMutex().Unlock();
      worker_draws += worker.done;
      given_up += worker.done < count ? 1u : 0u;
      if (g_fork_test_quiesced != nullptr) {
        scheduler.ForkCapture(0).Rollback(worker.from);
        DrawTemplateTestAccess::ForgetJob(context.GetForkExecutor(0));
      } else {
        scheduler.SpliceFork(0, worker.from, worker.to);
        LastWork::Splice(0, worker.noted_from, worker.noted_to);
        context.GetBufferCache().ApplyForkTouches(worker.lane.touched_buffers);
        context.GetTextureCache().MarkImagesAccessed(worker.lane.touched_images);
        DrawTemplateTestAccess::EndLane(scene.executor, context.GetForkExecutor(0));
      }
      worker.lane.touched_buffers.clear();
      worker.lane.touched_images.clear();
      HW::g_context_register_writes++;
    };
    // One frame: all bytes are on the card, then draws of the small buffer, by this thread and (fork) by a worker.
    const auto frame = [&](const std::function<void()> &before, uint32_t own = 4) {
      scene.Frame();
      around();
      scene.Draw();
      small();
      scene.Draw(); // opens the pass, and finds everything clean
      before();
      if (fork) {
        window(4, 0);
      } else {
        for (uint32_t i = 0; i < own; i++) {
          scene.Draw();
        }
      }
      GameWrites::s_when = When::Never;
    };
    g_draw_template_game_writes = &GameWrites::Now;
    settle(around);
    settle([&] { small(); });
    for (uint32_t i = 0; i < 4; i++) {
      frame([] {});
    }
    end("quiet", 0, 8);

    const auto arm = [&](When when, uint32_t writes = 1) {
      GameWrites::s_worker_only = fork;
      GameWrites::s_left = writes;
      GameWrites::s_when = when;
    };
    // --- Behind the hit's answer.
    for (uint32_t i = 0; i < 16; i++) {
      frame([&] { arm(When::BehindAnswer); });
    }
    end("a write behind the answer, the same descriptor", 0, 48);
    for (uint32_t i = 0; i < 16; i++) {
      frame([&] {
        small(16u + i % 4u * 16u); // another one, in the same buffer
        arm(When::BehindAnswer);
      });
    }
    end("a write behind the answer, a buffer that moves", 0, 48);
    // --- Between the answers and the normal way: this binds a copy of the small buffer's new bytes, then it brings the same
    // bytes to the card for the large one around it, and behind the draw the small one looks kept again. (A worker cannot
    // bring bytes to the card, so it has no such draw.)
    if (!fork) {
      for (uint32_t i = 0; i < 16; i++) {
        scene.Frame();
        around();
        scene.Draw();
        arm(When::BeforeNormalWay);
        scene.Draw();
        GameWrites::s_when = When::Never;
      }
      end("a write before the normal way", 0, 16);
    }
    // --- From a thread of its own, at any time, all over the buffers.
    {
      std::atomic<bool> stop = false;
      std::atomic<uint32_t> writes = 0;
      std::thread game([&] {
        std::mt19937 random(1);
        while (!stop.load()) {
          const uint64_t address = GameWrites::Around + (random() % 0x3000u) * 4u;
          // What the engine's exception handler does when a game thread writes to a page that is on the card. (The bytes stay as
          // they are: this program has no such handler, and the page may be protected again before the write.)
          (void)context.HandleFault(PageFaultAccess::Write, address);
          writes++;
          // (Now and then, so that most buffers are found clean.)
          const auto until = std::chrono::steady_clock::now() + std::chrono::nanoseconds(random() % 200000u);
          while (std::chrono::steady_clock::now() < until) {
          }
        }
      });
      const char *const text = std::getenv("KYTY_TEST_WRITES_FRAMES");
      const auto frames = text != nullptr ? static_cast<uint32_t>(std::atoi(text)) : 600u;
      for (uint32_t i = 0; i < frames; i++) {
        frame([&] { small(i % 4u * 16u); }, 4);
        for (uint32_t k = 0; !fork && k < 16; k++) { // Bytes that go to the card, and one buffer in the other.
          around();
          scene.Draw();
        }
        if (i % 32u == 31) {
          scheduler.Finish();
        }
      }
      stop = true;
      game.join();
      GameWrites::s_writes = writes.load();
      end("a thread that writes", 0, frames);
    }
    // --- What was written before the draw and is kept all the same (by a switch for tests) is found, and so it is while the
    // game goes on writing behind the answer.
    for (const bool more : {false, true}) {
      for (uint32_t i = 0; i < 8; i++) {
        frame([&] {
          scene.Write(GameWrites::Small, static_cast<float>(i));
          g_draw_template_keeps_dirty = true;
          if (more) {
            arm(When::BehindAnswer);
          }
        }, 1);
        g_draw_template_keeps_dirty = false;
      }
      end(more ? "a stale buffer, and a write behind the answer" : "a stale buffer", 8, 8);
    }
    g_draw_template_game_writes = nullptr;
    g_fork_test_workers = nullptr;
    (void)log->End();
    std::printf("%s", story.c_str());
    if (fork) {
      std::printf("  %u draws of workers, %u times given up\n", worker_draws, given_up);
    }
    Require(name, "writes", wrong_steps == 0, std::to_string(wrong_steps) + " steps are not as they have to be");
  }
  g_fork_on = g_fork_read_only = false;
  while (CardMemory::GiveBackKept(graphics->allocator, {GiveBack::Most, 0}, UINT64_MAX).entries != 0) {
  }
  graphics->DestroyAllocator();
  std::printf("[gpu]     %-32s ok\n", name);
}

} // namespace Libs::Graphics
