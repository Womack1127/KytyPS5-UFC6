// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Random games into depth targets of every kind (20: layers and views of several, 16 bit, stencil, several samples, one address in
// two sizes and as a second level, with HTILE in every other game), each played twice: with templates and the normal way. Every
// texel of every layer has to be the same. After the critic's games for the draws into a depth target alone.
// (--draw-template-targets-only, -check-only; with Multi-thread rendering's workers: -fork-only, -fork-check-only. By hand: SEED,
// SEEDS and STEPS in the environment, KIND=<a part of a kind's name>; SAME=1 plays without templates both times.)
// Behind DrawTemplateGames.inc.
namespace Libs::Graphics {
namespace {
struct DepthTargetGame {
  using Scene = DrawTemplateScene;
  using Access = DrawTemplateTestAccess;
  // One kind of depth target: address, format, stencil, layers, HTILE, samples (log2), side.
  struct Kind {
    const char *name;
    uint64_t depth, stencil, htile;
    bool z16;
    uint32_t first, last, samples;
    uint32_t side;
    uint8_t mip;
  };
  static constexpr uint64_t M = Scene::Base + 0x100000;
  static const std::vector<Kind> &Kinds() {
    static const std::vector<Kind> kinds{
        {"Z32F S8", M, M + 0x40000, M + 0x280000, false, 0, 0, 0, 32, 0},
        {"Z32F", M + 0x10000, 0, M + 0x288000, false, 0, 0, 0, 32, 0},
        {"Z16", M + 0x20000, 0, M + 0x290000, true, 0, 0, 0, 32, 0},
        {"Z16 S8", M + 0x30000, M + 0x50000, M + 0x298000, true, 0, 0, 0, 32, 0},
        {"array S8, layer 0", M + 0x80000, M + 0xc0000, M + 0x2a0000, false, 0, 0, 0, 32, 0},
        {"array S8, layer 1", M + 0x80000, M + 0xc0000, M + 0x2a0000, false, 1, 1, 0, 32, 0},
        {"array S8, layer 3", M + 0x80000, M + 0xc0000, M + 0x2a0000, false, 3, 3, 0, 32, 0},
        {"array, layer 0", M + 0x100000, 0, M + 0x2c0000, false, 0, 0, 0, 32, 0},
        {"array, layer 1", M + 0x100000, 0, M + 0x2c0000, false, 1, 1, 0, 32, 0},
        {"array, layer 2", M + 0x100000, 0, M + 0x2c0000, false, 2, 2, 0, 32, 0},
        {"array, layer 3", M + 0x100000, 0, M + 0x2c0000, false, 3, 3, 0, 32, 0},
        {"array Z16, layer 2", M + 0x140000, 0, M + 0x2e0000, true, 2, 2, 0, 32, 0},
        {"array Z16, layer 1 of 3", M + 0x140000, 0, M + 0x2e0000, true, 1, 1, 0, 32, 0},
        {"array, layers 1 to 3", M + 0x180000, 0, 0, false, 1, 3, 0, 32, 0},
        {"4 samples S8", M + 0x1c0000, M + 0x1e0000, 0, false, 0, 0, 2, 32, 0},
        {"4 samples", M + 0x200000, 0, 0, false, 0, 0, 2, 32, 0},
        {"one place, 32", M + 0x220000, 0, 0, false, 0, 0, 0, 32, 0},
        {"one place, 16", M + 0x220000, 0, 0, false, 0, 0, 0, 16, 0},
        {"one place S8, 32", M + 0x230000, M + 0x240000, 0, false, 0, 0, 0, 32, 0},
        {"one place S8, mip 1", M + 0x230000, M + 0x240000, 0, false, 0, 0, 0, 32, 1},
    };
    return kinds;
  }
  static void Target(Scene &scene, const Kind &k, bool htile) {
    HW::DepthRenderTarget d{};
    d.z_info.format = k.z16 ? Prospero::DepthFormat::kZ16 : Prospero::DepthFormat::kZ32F;
    d.z_info.num_samples = k.samples;
    d.z_read_base_addr = d.z_write_base_addr = k.depth;
    d.depth_view.slice_start = k.first;
    d.depth_view.slice_max = k.last;
    d.depth_view.current_mip_level = k.mip;
    if (k.stencil != 0) {
      d.stencil_info.format = Prospero::StencilFormat::k8UInt;
      d.stencil_info.htile_stencil_disabled = true;
      d.stencil_read_base_addr = d.stencil_write_base_addr = k.stencil;
    }
    if (htile && k.htile != 0) {
      d.z_info.htile_acceleration = true;
      d.z_info.texture_compatibility = Prospero::TextureCompatiblePlaneCompression::kEnable;
      d.z_info.z_compare_base = Prospero::ZCompareBase::kZMax;
      d.htile_data_base_addr = k.htile;
      if (k.stencil != 0) {
        d.stencil_info.texture_compatibility = Prospero::TextureCompatibleStencil::kEnable;
        d.stencil_info.htile_stencil_disabled = false;
      }
    }
    d.size = {static_cast<uint16_t>(k.side - 1), static_cast<uint16_t>(k.side - 1), true};
    scene.registers.SetDepthRenderTarget(d);
    HW::AaConfig aa{};
    aa.msaa_num_samples = static_cast<uint8_t>(k.samples);
    scene.registers.SetAaConfig(aa);
  }
  struct Look {
    size_t kind;
    int scissor, viewport, corners, indices, cull, bias, compare, state, stencil, ps, clip;
  };
  static Look Roll(const auto &roll, size_t kind) {
    return {kind, roll(3), roll(2), roll(3), roll(2), roll(3), roll(3), roll(4), roll(4), roll(3), roll(3), roll(4) == 0};
  }
  static uint32_t Key(const Look &l, bool clear, int value) {
    uint32_t h = 7;
    for (const int v :
         {static_cast<int>(l.kind), l.scissor, l.viewport, l.cull, l.bias, l.compare, l.state, l.stencil, l.ps, l.clip, static_cast<int>(clear), value})
      h = h * 1000003u + static_cast<uint32_t>(v) + 1u;
    return h;
  }
  static void Use(Scene &scene, const Look &l, bool htile, bool clear, int value) {
    auto &r = scene.registers;
    Target(scene, Kinds()[l.kind], htile);
    r.SetRenderTargetMask(0);
    r.SetShaderMask(0);
    r.SetViewportScissor(0, 0, 0, l.scissor == 0 ? 32 : l.scissor == 1 ? 20 : 12, l.scissor == 1 ? 9 : 32, false);
    r.SetViewportScaleOffset(0, l.viewport ? 8 : 16, l.viewport ? 8 : 16, l.viewport ? 8 : 16, 16, 0.5f, 0.5f);
    HW::ModeControl mode{};
    mode.cull_front = l.cull == 1;
    mode.cull_back = l.cull == 2;
    mode.poly_offset_front_enable = mode.poly_offset_back_enable = l.bias != 0;
    r.SetModeControl(mode);
    r.SetPolyOffset({.neg_num_db_bits = static_cast<int8_t>(Kinds()[l.kind].z16 ? -16 : -23),
                     .db_is_float_fmt = !Kinds()[l.kind].z16,
                     .clamp = l.bias == 1 ? 0.25f : 0.0f,
                     .front_scale = 16,
                     .front_offset = l.bias == 1 ? 4096.0f : 64.0f,
                     .back_scale = 16,
                     .back_offset = l.bias == 1 ? 1.0f : 64.0f});
    HW::DepthControl c{};
    c.z_enable = l.state != 3 || Kinds()[l.kind].stencil == 0; // 3: the stencil alone
    c.z_write_enable = l.state != 2;
    constexpr std::array compare{vk::CompareOp::eAlways, vk::CompareOp::eLess, vk::CompareOp::eGreaterOrEqual, vk::CompareOp::eLessOrEqual};
    c.zfunc = static_cast<uint8_t>(compare[static_cast<size_t>(l.compare)]);
    c.stencil_enable = c.backface_enable = Kinds()[l.kind].stencil != 0 && (l.stencil != 0 || !c.z_enable);
    c.stencilfunc = c.stencilfunc_bf = static_cast<uint8_t>(vk::CompareOp::eAlways);
    r.SetDepthControl(c);
    const auto add = static_cast<uint8_t>(Prospero::StencilOp::kAddWrap), inv = static_cast<uint8_t>(Prospero::StencilOp::kInvert);
    const auto front = l.stencil == 2 ? inv : add;
    r.SetStencilControl({front, front, front, add, add, add});
    r.SetStencilMask({0, 0xff, 0xff, 1, 0, 0xff, 0xff, 1});
    HW::ClipControl clip{};
    clip.dx_clip_space = l.clip != 0;
    r.SetClipControl(clip);
    r.SetDepthClearValue(value == 0 ? 0.0f : value == 1 ? 1.0f : 0.75f);
    r.SetRenderControl({.depth_clear_enable = clear, .stencil_clear_enable = clear && Kinds()[l.kind].stencil != 0});
    r.SetDepthShaderControl({.shader_kill_enable = l.ps == 2});
    const uint32_t inputs = l.ps == 2 ? 0x102 : 2;
    r.SetPsInputEna(inputs);
    r.SetPsInputAddr(inputs);
    scene.Picture(Scene::Texture);
    scene.Pixel(Scene::Second::None);
    if (l.ps == 0)
      scene.shaders.SetPsShaderBase(0);
    if (l.ps == 2)
      scene.shaders.SetPsShaderBase(RandomGame::AlphaTestShader());
    scene.Buffer(12, Scene::Constants, 4);
    scene.Corners(l.corners == 0 ? Scene::SmallCorners : Scene::Base + 0x34000);
    scene.indices = l.indices ? Scene::Base + 0x30200 : Scene::Base + 0x30000;
    scene.Key(Key(l, clear, value));
  }
  static void Prepare(Scene &scene) {
    const std::array<uint16_t, 3> other{0, 2, 1};
    std::memcpy(reinterpret_cast<void *>(Scene::Base + 0x30200), other.data(), sizeof(other));
  }
  // Every value of every picture: all layers, the stencil, one sample of several.
  static void Read(GraphicContext &graphics, Scene &scene, const Kind &k, std::vector<u32> &seen) {
    auto &cache = scene.context.GetTextureCache();
    auto ids = TextureCacheTestAccess::FindImages(cache, k.depth, 0x1000, false);
    seen.push_back(static_cast<u32>(ids.size()));
    for (const auto id : ids) {
      auto &image = cache.GetImage(id);
      if (!image.info.IsDepth())
        continue;
      const auto w = image.info.extent.width, h = image.info.extent.height;
      seen.push_back(w);
      seen.push_back(image.info.resources.layers);
      seen.push_back(static_cast<u32>(image.backing.format));
      for (uint32_t layer = 0; layer < image.info.resources.layers; layer++)
        for (const bool stencil : {false, true}) {
          if (stencil && !(ImageViewOps::DepthAspectMask(image.backing.format) & vk::ImageAspectFlagBits::eStencil))
            continue;
          const uint32_t bytes = stencil ? 1 : image.backing.format == vk::Format::eD16Unorm || image.backing.format == vk::Format::eD16UnormS8Uint ? 2 : 4;
          Buffer probe(graphics, scene.scheduler, MemoryUsage::Download, 0, vk::BufferUsageFlagBits::eTransferDst, 65536);
          scene.scheduler.EndRendering();
          auto command = scene.scheduler.Current().Handle();
          vk::Image from = image.backing.image;
          VmaAllocation allocation = nullptr;
          vk::ImageView one, many;
          uint32_t from_layer = layer;
          if (image.backing.samples > 1) {
            image.Transit(vk::ImageLayout::eDepthStencilAttachmentOptimal,
                          vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eDepthStencilAttachmentWrite, {}, command);
            vk::ImageCreateInfo info{};
            info.imageType = vk::ImageType::e2D;
            info.format = image.backing.format;
            info.extent = vk::Extent3D{w, h, 1};
            info.mipLevels = info.arrayLayers = 1;
            info.usage = vk::ImageUsageFlagBits::eDepthStencilAttachment | vk::ImageUsageFlagBits::eTransferSrc;
            VmaAllocationCreateInfo how{};
            how.usage = VMA_MEMORY_USAGE_AUTO;
            VkImage raw{};
            const VkImageCreateInfo plain = info;
            EXIT_IF(vmaCreateImage(graphics.allocator, &plain, &how, &raw, &allocation, nullptr) != VK_SUCCESS);
            from = raw;
            from_layer = 0;
            vk::ImageViewCreateInfo view{};
            view.viewType = vk::ImageViewType::e2D;
            view.format = info.format;
            view.subresourceRange = vk::ImageSubresourceRange{ImageViewOps::DepthAspectMask(info.format), 0, 1, 0, 1};
            view.image = from;
            EXIT_IF(graphics.device.createImageView(&view, nullptr, &one) != vk::Result::eSuccess);
            view.image = image.backing.image;
            view.subresourceRange.baseArrayLayer = layer;
            EXIT_IF(graphics.device.createImageView(&view, nullptr, &many) != vk::Result::eSuccess);
            const auto move = [&](vk::ImageLayout a, vk::ImageLayout b) {
              vk::ImageMemoryBarrier barrier{};
              barrier.oldLayout = a;
              barrier.newLayout = b;
              barrier.image = from;
              barrier.subresourceRange = vk::ImageSubresourceRange{ImageViewOps::DepthAspectMask(info.format), 0, 1, 0, 1};
              barrier.srcAccessMask = barrier.dstAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite;
              command.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eAllCommands, {}, 0, nullptr, 0, nullptr, 1,
                                      &barrier);
            };
            move(vk::ImageLayout::eUndefined, vk::ImageLayout::eDepthStencilAttachmentOptimal);
            vk::RenderingAttachmentInfo depth{};
            depth.imageView = many;
            depth.imageLayout = depth.resolveImageLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
            depth.resolveMode = vk::ResolveModeFlagBits::eSampleZero;
            depth.resolveImageView = one;
            depth.loadOp = vk::AttachmentLoadOp::eLoad;
            depth.storeOp = vk::AttachmentStoreOp::eStore;
            vk::RenderingInfo pass{};
            pass.renderArea.extent = vk::Extent2D{w, h};
            pass.layerCount = 1;
            pass.pDepthAttachment = &depth;
            const bool has = static_cast<bool>(ImageViewOps::DepthAspectMask(info.format) & vk::ImageAspectFlagBits::eStencil);
            pass.pStencilAttachment = has ? &depth : nullptr;
            command.beginRendering(&pass);
            command.endRendering();
            move(vk::ImageLayout::eDepthStencilAttachmentOptimal, vk::ImageLayout::eTransferSrcOptimal);
          } else {
            image.Transit(vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead, {}, command);
          }
          vk::BufferImageCopy copy{};
          copy.imageSubresource = vk::ImageSubresourceLayers{stencil ? vk::ImageAspectFlagBits::eStencil : vk::ImageAspectFlagBits::eDepth, 0, from_layer, 1};
          copy.imageExtent = vk::Extent3D{w, h, 1};
          command.copyImageToBuffer(from, vk::ImageLayout::eTransferSrcOptimal, probe.Handle(), 1, &copy);
          scene.scheduler.Finish();
          probe.Invalidate(0, 65536);
          for (uint32_t i = 0; i < w * h; i++) {
            u32 v = 0;
            std::memcpy(&v, probe.Mapped().data() + i * bytes, bytes);
            seen.push_back(v);
          }
          if (allocation != nullptr) {
            graphics.device.destroyImageView(one);
            graphics.device.destroyImageView(many);
            vmaDestroyImage(graphics.allocator, static_cast<VkImage>(from), allocation);
          }
        }
    }
  }
  struct Out {
    std::vector<u32> seen;
    std::vector<std::pair<size_t, std::string>> marks;
    std::map<std::string, std::pair<uint32_t, uint32_t>> by;
    uint64_t hits = 0, draws = 0, whits = 0, wdraws = 0, dropped = 0, stopped = 0;
    std::string line, story;
  };

  static Out Play(VulkanHarness &vulkan, uint32_t seed, uint32_t steps, bool templates, bool fork) {
    Out out;
    auto graphics = std::make_unique<GraphicContext>();
    vulkan.OwnContext(*graphics);
    {
      Scene scene(*graphics, fork);
      Prepare(scene);
      auto &book = DrawTemplateCounts::TheBook();
      auto &scheduler = scene.scheduler;
      auto &context = scene.context;
      std::array<ForkTestWorker, ForkLanes> workers;
      g_fork_test_workers = &workers;
      for (uint32_t i = 0; i < ForkLanes; i++)
        workers[i].lane.index = i;
      std::mt19937 random(seed);
      const auto roll = [&](int n) { return static_cast<int>(random() % static_cast<uint32_t>(n)); };
      const bool htile = seed % 2 == 1;
      const auto &kinds = Kinds();
      const char *only = std::getenv("KIND");
      std::vector<size_t> used;
      if (only != nullptr) {
        for (size_t i = 0; i < kinds.size(); i++)
          if (std::string(kinds[i].name).find(only) != std::string::npos)
            used.push_back(i);
      } else {
        const auto first = static_cast<size_t>(roll(static_cast<int>(kinds.size())));
        for (size_t i = 0; i < 4; i++)
          used.push_back((first + i) % kinds.size());
      }
      std::vector<Look> looks;
      for (size_t i = 0; i < (fork ? 12u : 8u); i++)
        looks.push_back(Roll(roll, used[i % used.size()]));
      const auto forget = [&] {
        if (!templates) {
          Access::Forget(scene.executor);
          if (fork)
            for (uint32_t i = 0; i < ForkLanes; i++)
              Access::Forget(context.GetForkExecutor(i));
        }
      };
      std::vector<int> value(kinds.size(), 0);
      std::string name;
      const auto count = [&](size_t kind, uint32_t n) {
        const auto line = book.TakeLine({});
        out.line = line;
        const auto h = LineNumber(line, "hits=");
        out.hits += h;
        out.draws += n;
        auto &b = out.by[kinds[kind].name];
        b.first += static_cast<uint32_t>(h);
        b.second += n;
        if (line.find("mt=worker-hits:") != std::string::npos)
          out.whits += LineNumber(line, "mt=worker-hits:");
      };
      const auto clear = [&](size_t kind) { // by a register, a draw of its own
        Look l{kind, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0};
        Use(scene, l, htile, true, value[kind]);
        scene.Height(0.5f);
        forget();
        scene.Draw();
        count(kind, 1);
      };
      for (const auto kind : used)
        clear(kind);
      const auto draw = [&](const Look &l, float height, uint32_t n) {
        for (uint32_t i = 0; i < n; i++) {
          Use(scene, l, htile, false, value[l.kind]);
          scene.Word(0.1f * static_cast<float>(i));
          scene.Height(height);
          scene.Draw();
        }
      };
      const auto read = [&] {
        std::set<uint64_t> done;
        for (const auto kind : used)
          if (done.insert(kinds[kind].depth).second) {
            out.marks.emplace_back(out.seen.size(), kinds[kind].name);
            Read(*graphics, scene, kinds[kind], out.seen);
          }
      };
      for (uint32_t step = 0; step < steps; step++) {
        const int what = roll(100);
        const auto which = static_cast<size_t>(roll(static_cast<int>(looks.size())));
        const float height = static_cast<float>(roll(9)) / 10.0f;
        const auto say = [&](const std::string &t) { out.story += " " + std::to_string(step) + ":" + t; };
        if (what < 60) {
          forget();
          if (fork && what < 40) {
            const auto l = looks[which];
            const auto kind = l.kind;
            std::vector<Look> same;
            for (const auto &o : looks)
              if (o.kind == kind)
                same.push_back(o);
            const auto other = [&] { return same[static_cast<size_t>(roll(static_cast<int>(same.size())))]; };
            const std::array<Look, 2> theirs{other(), other()};
            const Look rest = other(), again = other();
            const uint32_t cnt = 1u + static_cast<uint32_t>(roll(2)), n = 2u + static_cast<uint32_t>(roll(5)), m = static_cast<uint32_t>(roll(4));
            const std::array<float, 2> heights{static_cast<float>(roll(9)) / 10.0f, static_cast<float>(roll(9)) / 10.0f};
            draw(l, height, 2);
            bool forked = scheduler.ForkPossible() && scheduler.Current().IsRendering();
            if (forked) {
              scheduler.PopPendingOperations(false);
              for (uint32_t i = 0; i < cnt; i++) {
                auto &w = workers[i];
                Use(scene, theirs[i], htile, false, value[kind]);
                scene.Height(heights[i]);
                w.registers = scene.registers;
                w.user_config = scene.user_config;
                w.shaders = scene.shaders;
                w.word = 0;
                w.draws = n;
                (void)scheduler.PrepareForkCommand(i, w.registers, w.user_config, w.shaders);
                Access::BeginLane(context.GetForkExecutor(i), scene.executor);
              }
              const auto kept = scene.indices;
              bool alike = true;
              for (uint32_t i = 0; i < cnt; i++)
                alike = alike && theirs[i].indices == theirs[0].indices;
              (void)kept;
              (void)alike;
              g_fork_stop.store(false, std::memory_order_release);
              g_fork_test_quiesced = nullptr;
              context.GetMutex().Lock();
              // (Args() reads scene.indices: all of one window have the same ones.)
              scene.indices = theirs[0].indices ? Scene::Base + 0x30200 : Scene::Base + 0x30000;
              for (uint32_t i = 0; i < cnt; i++)
                workers[i].thread = std::thread([&scene, &w = workers[i]] { w.Run(scene); });
              t_fork_quiesce = &ForkTestQuiesce;
              for (uint32_t i = 0; i < m; i++) {
                Look o = l;
                o.indices = theirs[0].indices;
                draw(o, height, 1);
              }
              const bool drop = roll(6) == 0;
              if (drop)
                ForkTestQuiesce("the critic throws it away"); // a hand-over thrown away
              t_fork_quiesce = nullptr;
              for (uint32_t i = 0; i < cnt; i++) {
                if (workers[i].thread.joinable())
                  workers[i].thread.join();
                out.stopped += workers[i].why != nullptr && !drop;
              }
              context.GetMutex().Unlock();
              const auto theirs_draw = [&](uint32_t i, uint32_t from) {
                Look o = theirs[i];
                o.indices = theirs[0].indices;
                for (uint32_t k = from; k < n; k++) {
                  Use(scene, o, htile, false, value[kind]);
                  scene.Word(static_cast<float>(k));
                  scene.Height(heights[i]);
                  scene.Draw();
                }
              };
              if (g_fork_test_quiesced != nullptr) {
                out.dropped++;
                for (uint32_t i = 0; i < cnt; i++) {
                  scheduler.ForkCapture(i).Rollback(workers[i].from);
                  Access::ForgetJob(context.GetForkExecutor(i));
                  workers[i].lane.touched_buffers.clear();
                  workers[i].lane.touched_images.clear();
                }
                for (uint32_t i = 0; i < cnt; i++)
                  theirs_draw(i, 0);
                draw(rest, height, 2);
              } else {
                uint32_t last = 0;
                for (uint32_t i = 0; i < cnt; i++) {
                  auto &w = workers[i];
                  if (i > 0 && workers[i - 1].done < n) {
                    scheduler.ForkCapture(i).Rollback(w.from);
                    Access::ForgetJob(context.GetForkExecutor(i));
                    w.lane.touched_buffers.clear();
                    w.lane.touched_images.clear();
                    w.done = 0;
                    continue;
                  }
                  last = i;
                  scheduler.SpliceFork(i, w.from, w.to);
                  LastWork::Splice(i, w.noted_from, w.noted_to);
                  context.GetBufferCache().ApplyForkTouches(w.lane.touched_buffers);
                  context.GetTextureCache().MarkImagesAccessed(w.lane.touched_images);
                  w.lane.touched_buffers.clear();
                  w.lane.touched_images.clear();
                  out.wdraws += w.done;
                }
                HW::g_context_register_writes++;
                t_fork_executor = &context.GetForkExecutor(last);
                t_image_lane = last + 1u;
                const auto writes = HW::g_context_register_writes;
                HW::g_context_register_writes = ++workers[last].cx_writes;
                for (uint32_t i = last; i < cnt; i++)
                  theirs_draw(i, i == last ? workers[i].done : 0);
                draw(rest, height, 2);
                workers[last].cx_writes = HW::g_context_register_writes + 1u;
                HW::g_context_register_writes = writes + 1u;
                Access::EndLane(scene.executor, context.GetForkExecutor(last));
                t_fork_executor = nullptr;
                t_image_lane = 0;
              }
            } else {
              for (uint32_t i = 0; i < cnt; i++) {
                Look o = theirs[i];
                o.indices = theirs[0].indices;
                for (uint32_t k = 0; k < n; k++) {
                  Use(scene, o, htile, false, value[kind]);
                  scene.Word(static_cast<float>(k));
                  scene.Height(heights[i]);
                  scene.Draw();
                }
              }
              draw(rest, height, 2);
              (void)roll(6);
            }
            draw(again, height, 1);
            count(kind, 0);
            say("window " + std::to_string(kind));
          } else {
            draw(looks[which], height, 1);
            count(looks[which].kind, 1);
            say((out.line.find(" hits=1/1") != std::string::npos ? "HIT" : "draw") + std::to_string(which));
          }
        } else if (what < 74) {
          scene.Frame();
          say("frame");
        } else if (what < 82) {
          const auto kind = used[static_cast<size_t>(roll(static_cast<int>(used.size())))];
          const int v = roll(3);
          if (roll(2))
            value[kind] = v;
          clear(kind);
          say("clear" + std::to_string(kind));
        } else if (what < 88) {
          const auto kind = used[static_cast<size_t>(roll(static_cast<int>(used.size())))];
          const bool st = roll(2) != 0;
          if (htile && kinds[kind].htile)
            (void)context.GetTextureCache().ClearMeta(kinds[kind].htile, st);
          say("fill" + std::to_string(kind));
        } else if (what < 92) {
          scene.scheduler.Finish();
          say("finish");
        } else if (what < 96) {
          scene.Compute(static_cast<float>(roll(9)));
          say("compute");
        } else {
          read();
          say("read");
        }
      }
      read();
      g_fork_test_workers = nullptr;
    }
    if (fork)
      g_fork_on = g_fork_read_only = false;
    EndTestContext(graphics);
    return out;
  }
};
} // namespace
void CheckDepthTargetGames(VulkanHarness &vulkan, bool fork, bool check, uint32_t usual) {
  constexpr const char *name = "DepthTargetGames";
  const auto number = [](const char *variable, uint32_t otherwise) {
    const char *text = std::getenv(variable);
    return text != nullptr ? static_cast<uint32_t>(std::strtoul(text, nullptr, 10)) : otherwise;
  };
  const uint32_t from = number("SEED", 1), games = number("SEEDS", usual), steps = number("STEPS", 120);
  uint32_t bad = 0, unended = 0;
  DepthTargetGame::Out sum;
  std::string first;
  for (uint32_t seed = from; seed < from + games; seed++) {
    const auto wanted = DepthTargetGame::Play(vulkan, seed, steps, false, fork),
               seen = DepthTargetGame::Play(vulkan, seed, steps, number("SAME", 0) == 0, fork);
    size_t differ = wanted.seen.size() != seen.seen.size(), at = 0;
    for (size_t i = 0; i < std::min(wanted.seen.size(), seen.seen.size()); i++) {
      if (wanted.seen[i] != seen.seen[i] && differ++ == 0) {
        at = i;
      }
    }
    unended += HitsWithoutEnd(DrawTemplateCounts::TheBook().TakeLine({})) != 0;
    if (differ != 0 && bad++ == 0) {
      std::string place;
      for (const auto &[i, kind] : seen.marks) {
        if (i <= at) {
          place = kind;
        }
      }
      first = "game " + std::to_string(seed) + ": " + std::to_string(differ) + " values differ, first in " + place + "; its steps:" + seen.story;
    }
    sum.hits += seen.hits, sum.whits += seen.whits, sum.wdraws += seen.wdraws, sum.dropped += seen.dropped, sum.stopped += seen.stopped;
    for (const auto &[kind, counts] : seen.by) {
      sum.by[kind].first += counts.first;
    }
  }
  const auto line = DrawTemplateCounts::TheBook().TakeLine({});
  std::printf(
      "[gpu]     %-32s %u games, %zu kinds of targets, %llu hits, %llu of them by workers, %llu windows dropped, %llu workers stopped, given up %llu, without an end %lld; %u games differ\n",
      name, games, sum.by.size(), static_cast<unsigned long long>(sum.hits), static_cast<unsigned long long>(sum.whits),
      static_cast<unsigned long long>(sum.dropped), static_cast<unsigned long long>(sum.stopped),
      static_cast<unsigned long long>(LineNumber(line, " given-up=")), static_cast<long long>(HitsWithoutEnd(line)), bad);
  Require(name, "games", bad == 0, std::to_string(bad) + " of " + std::to_string(games) + " games look different. " + first);
  Require(name, "hits", unended == 0, "a hit was neither drawn nor given up: " + line);
  Require(name, "check mode", !check || (line.find(" verify-diff=0/") != std::string::npos && line.find(" verify-diff=0/0 ") == std::string::npos), line);
  if (games >= usual) { // Every kind has hits, and with workers some of theirs.
    Require(name, "kinds", sum.by.size() == DepthTargetGame::Kinds().size(), std::to_string(sum.by.size()) + " kinds came");
    for (const auto &[kind, counts] : sum.by) {
      Require(name, "kinds", counts.first != 0, kind + " has no hit");
    }
    Require(name, "workers", !fork || (sum.whits != 0 && sum.dropped != 0), "no hit by a worker, or no window dropped");
  }
  std::printf("[gpu]     %-32s ok\n", name);
}
} // namespace Libs::Graphics
