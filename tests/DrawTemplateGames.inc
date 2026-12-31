// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Random games, each played twice: with templates, and with a table that forgets every draw, so that all go the normal way.
// Every target has to look the same, value by value: colors, depth, stencil. Six kinds of draws in each game, with changing
// viewport, scissor, blend constants, offset, depth and stencil state, targets, pictures, buffers and shaders; about half of
// them go into a depth target alone, without a pixel shader or with an alpha test. In between: compute steps, writes by the
// CPU, submissions, targets read back. (--draw-template-random-only; --draw-template-random-check-only: with the check mode.
// By hand: SEED, SEEDS and STEPS in the environment; SAME=1 plays without templates both times. After the critic's games of round 3.)
// Behind DescriptorBufferGpuTests.inc.
#include <random>

namespace Libs::Graphics {
namespace {

struct RandomGame {
  using Scene = DrawTemplateScene;
  using Access = DrawTemplateTestAccess;
  enum class Into { Color, DepthAlone, DepthAloneAlphaTest };
  struct Material {
    Into into;
    int scissor, viewport, blend, offset, depth, mask, target, second_depth, pixel, indices, corners, picture, buffer, second, clear;
  };
  struct Result {
    std::vector<u32> seen;
    uint32_t hits = 0, depth_draws = 0, depth_hits = 0;
    std::string story;
  };

  static Result Play(VulkanHarness &vulkan, uint32_t seed, uint32_t steps, bool templates) {
    constexpr const char *name = "DrawTemplateGames";
    Result result;
    auto graphics = std::make_unique<GraphicContext>();
    vulkan.OwnContext(*graphics);
    {
      Scene scene(*graphics);
      auto &registers = scene.registers;
      auto &book = DrawTemplateCounts::TheBook();
      for (const auto slot : {0u, 3u}) {
        registers.SetBlendControl(slot, {.color_srcblend = static_cast<uint8_t>(Prospero::BlendFactor::kConstantColor),
                                         .alpha_srcblend = static_cast<uint8_t>(Prospero::BlendFactor::kConstantColor), .enable = true});
      }
      constexpr auto add = static_cast<uint8_t>(Prospero::StencilOp::kAddWrap);
      registers.SetStencilControl({add, add, add, add, add, add});
      registers.SetStencilMask({0, 0xff, 0xff, 1, 0, 0xff, 0xff, 1});
      std::mt19937 random(seed);
      const auto roll = [&](int n) { return static_cast<int>(random() % static_cast<uint32_t>(n)); };
      scene.htile = seed % 2u == 1; // Every other game has HTILE, and clears it.
      std::vector<Material> materials;
      for (int i = 0; i < 6; i++) {
        Material m{};
        const int into = roll(6);
        m.into = into < 3 ? Into::Color : into < 5 ? Into::DepthAlone : Into::DepthAloneAlphaTest;
        m.scissor = roll(2), m.viewport = roll(3) == 0, m.blend = roll(3), m.offset = roll(2), m.depth = roll(3), m.mask = roll(3);
        m.target = roll(2), m.second_depth = roll(3) == 0, m.pixel = roll(6), m.indices = roll(5) == 0, m.corners = roll(3);
        m.picture = roll(4), m.buffer = roll(6), m.second = roll(5), m.clear = roll(2);
        if (m.target == 0 && m.picture == 3) {
          m.picture = 2; // (Never its own target.)
        }
        materials.push_back(m);
      }
      const auto use = [&](const Material &m) {
        const bool color = m.into == Into::Color;
        registers.SetViewportScissor(0, 0, 0, m.scissor ? 20 : 32, m.scissor ? 20 : 32, false);
        registers.SetViewportScaleOffset(0, m.viewport ? 8 : 16, m.viewport ? 8 : 16, m.viewport ? 8 : 16, 16, 0.5f, 0.5f);
        registers.SetBlendColor({m.blend == 0 ? 1.0f : 0.5f, m.blend == 1 ? 0.25f : 1.0f, 1, 1});
        auto offset = registers.GetPolyOffset();
        offset.front_offset = offset.back_offset = m.offset ? 2.0f : 4096.0f;
        registers.SetPolyOffset(offset);
        HW::DepthControl control{};
        control.z_enable = true;
        control.z_write_enable = m.depth != 1;
        control.zfunc = static_cast<uint8_t>(m.depth == 2 ? vk::CompareOp::eGreaterOrEqual : m.depth == 1 ? vk::CompareOp::eEqual : vk::CompareOp::eAlways);
        control.stencilfunc = control.stencilfunc_bf = static_cast<uint8_t>(vk::CompareOp::eAlways);
        control.stencil_enable = control.backface_enable = m.depth != 0;
        registers.SetDepthControl(control);
        const uint32_t mask = !color ? 0 : m.mask == 0 ? 0xf : m.mask == 1 ? 0xf00f : 0x7007;
        registers.SetRenderTargetMask(mask);
        registers.SetShaderMask(color ? 0xf00f : 0);
        const uint32_t inputs = m.into == Into::DepthAloneAlphaTest ? 0x102 : 2;
        registers.SetDepthShaderControl({.shader_kill_enable = m.into == Into::DepthAloneAlphaTest});
        registers.SetPsInputEna(inputs);
        registers.SetPsInputAddr(inputs);
        registers.SetColorBase(0, {.addr = m.target ? Scene::OtherTarget : Scene::Base + 0x10000});
        scene.DepthTarget(m.second_depth != 0);
        registers.SetDepthClearValue(m.clear ? 0.75f : 0.0f);
        const auto pixel = m.pixel == 5 && color ? Scene::Second::Reads : static_cast<Scene::Second>(m.pixel % 5);
        scene.Pixel(color ? pixel : Scene::Second::None);
        if (m.into == Into::DepthAloneAlphaTest) {
          scene.shaders.SetPsShaderBase(AlphaTestShader());
        } else if (m.into == Into::DepthAlone && m.pixel % 2 == 0) {
          scene.shaders.SetPsShaderBase(0);
        }
        scene.indices = m.indices ? Scene::OtherIndices : Scene::Base + 0x30000;
        scene.Corners(m.corners == 0 ? Scene::SmallCorners : m.corners == 1 ? Scene::LargeCorners : Scene::Base + 0x34000);
        switch (m.picture) {
          case 0: scene.Picture(Scene::Texture); break;
          case 1: scene.AnyPicture(Scene::Texture + 0x3000, 1); break; // tiled
          case 2: scene.Picture(Scene::Texture + 0x1000); break;
          default: scene.AnyPicture(Scene::Base + 0x10000, 0, Scene::Extent - 1, true); break; // a target
        }
        switch (m.buffer) {
          case 0: scene.Buffer(12, Scene::Constants + 4, 4); break;
          case 1: scene.Buffer(12, Scene::Large + 4, 0x3000); break;
          case 2: scene.Buffer(12, Scene::Written, 64); break;
          case 3: scene.Buffer(12, Scene::Written + 0x1000, 16); break;
          default: scene.Buffer(12, Scene::Texture, 64); break;
        }
        const bool writes = color && (pixel == Scene::Second::Writes || pixel == Scene::Second::WritesFirst);
        scene.Buffer(16, writes            ? (m.second < 3 ? Scene::Written + 0x1000 : Scene::Written + 0x2000)
                         : m.second == 0   ? Scene::Constants
                         : m.second == 1   ? Scene::Written + 0x1000
                         : m.second == 2   ? Scene::Written
                                           : Scene::Large + 0x4000, 16);
      };
      uint32_t fresh = 1u << 30;
      const auto look = [&] { // All targets, by a normal draw each that covers one texel.
        for (int target = 0; target < 2; target++) {
          Material m{};
          m.mask = 1, m.target = m.second_depth = target, m.corners = 2;
          use(m);
          registers.SetViewportScissor(0, 0, 0, 1, 1, false);
          Access::Forget(scene.executor);
          scene.Key(++fresh);
          scene.Word(1);
          scene.Height(0.5f);
          scene.Draw();
          (void)book.TakeLine({});
          const auto ids = Access::Targets(scene.executor);
          for (size_t plane = 0; plane < 4; plane++) {
            const auto values = vulkan.ReadCachedTexel(name, scene.context, ids[std::min<size_t>(plane, 2)], {}, {Scene::Extent, Scene::Extent, 1}, 0, 0, plane == 3);
            result.seen.insert(result.seen.end(), values.begin(), values.end());
          }
        }
      };
      for (int target = 0; target < 2; target++) { // (With HTILE a new target's stencil is whatever its memory had: cleared once.)
        Material m{};
        m.target = m.second_depth = target, m.corners = 2;
        use(m);
        registers.SetRenderControl({.depth_clear_enable = true, .stencil_clear_enable = true});
        Access::Forget(scene.executor);
        scene.Key(++fresh);
        scene.Draw();
        registers.SetRenderControl({});
        (void)book.TakeLine({});
      }
      for (uint32_t step = 0; step < steps; step++) {
        const int what = roll(100), a = roll(1000), b = roll(1000);
        const auto say = [&](const std::string &text) { result.story += " " + std::to_string(step) + ":" + text; };
        if (what < 66) {
          const auto which = static_cast<size_t>(a) % materials.size();
          const auto &m = materials[which];
          if (!templates) {
            Access::Forget(scene.executor);
          }
          use(m);
          scene.Key(100 + static_cast<uint32_t>(which)); // (Its registers never change in one game.)
          scene.Word(static_cast<float>(b % 7) / (m.into == Into::Color ? 1.0f : 8.0f));
          scene.Height(static_cast<float>(b % 9) / 10.0f);
          scene.Draw();
          const bool hit = book.TakeLine({}).find(" hits=1/1 ") != std::string::npos;
          result.hits += hit;
          if (m.into != Into::Color) {
            result.depth_draws++;
            result.depth_hits += hit;
          }
          say(std::string(hit ? "HIT" : "draw") + std::to_string(which) + (m.into == Into::Color ? "" : "d"));
        } else if (what < 74) {
          scene.Frame();
          say("frame");
        } else if (what < 84) {
          const std::array<uint64_t, 5> places{Scene::Written, Scene::Written, Scene::Written + 0x1000, Scene::OtherTexture, Scene::Written};
          scene.Compute(static_cast<float>(b % 50), places[static_cast<size_t>(a) % places.size()]);
          say("compute");
        } else if (what < 93) {
          const std::array<uint64_t, 6> places{Scene::Constants + 4, Scene::Texture, Scene::Texture + 0x3000, Scene::Texture + 0x1000, Scene::Large + 4, Scene::Large + 0x4000};
          scene.Write(places[static_cast<size_t>(a) % places.size()] + static_cast<uint64_t>(b % 4) * 4u, static_cast<float>(b % 50));
          say("write");
        } else if (what < 95 && scene.htile) {
          (void)scene.context.GetTextureCache().ClearMeta(Scene::HtileAddress(a % 2 == 1), b % 2 == 1);
          say("clear");
        } else if (what < 96) {
          scene.scheduler.Finish();
          say("finish");
        } else {
          look();
          say("look");
        }
      }
      look();
    }
    EndTestContext(graphics);
    return result;
  }
  // As in PlayDepthPasses: a pixel stays where its column is less than 16 times a picture, a buffer and the user word together.
  static uint64_t AlphaTestShader() {
    static std::vector<u32> code;
    if (code.empty()) {
      AppendVMovLiteral(&code, 20, 0x3f000000u);
      AppendVMovLiteral(&code, 21, 0x3f000000u);
      AppendVMovU32(&code, 30, 0);
      AppendVMovLiteral(&code, 7, 0x41800000u);
      code.insert(code.end(), {EncodeMimg0(0x27, 1), EncodeMimg1(4, 20, 0, 2), EncodeMubuf0(0x0c), EncodeMubuf1(5, 3, 30), EncodeVop2(0x03, 6, Vgpr(4), 5),
                               EncodeVop2(0x03, 6, 20, 6), EncodeVop2(0x08, 6, Vgpr(7), 6), EncodeVopc(0x14, Vgpr(6), 2), EncodeExp0(0x09, 0, true, false, true), EncodeExp1(0, 0, 0, 0)});
      AppendEnd(&code);
      ShaderMapUserData(reinterpret_cast<uint64_t>(code.data()),
                        {.type = Prospero::ShaderBinaryType::kPs, .code_size_bytes = static_cast<uint32_t>(code.size() * sizeof(u32))});
    }
    return reinterpret_cast<uint64_t>(code.data());
  }
};

} // namespace

void CheckRandomGames(VulkanHarness &vulkan, bool check) {
  constexpr const char *name = "DrawTemplateGames";
  const auto number = [](const char *variable, uint32_t otherwise) {
    const char *text = std::getenv(variable);
    return text != nullptr ? static_cast<uint32_t>(std::strtoul(text, nullptr, 10)) : otherwise;
  };
  const uint32_t from = number("SEED", 1), count = number("SEEDS", 40), steps = number("STEPS", 120);
  uint64_t hits = 0, depth_draws = 0, depth_hits = 0, looked = 0;
  uint32_t bad = 0, unended = 0;
  std::string first;
  for (uint32_t seed = from; seed < from + count; seed++) {
    const auto wanted = RandomGame::Play(vulkan, seed, steps, false);
    const auto seen = RandomGame::Play(vulkan, seed, steps, number("SAME", 0) == 0);
    Require(name, "normal way", wanted.hits == 0 && wanted.seen.size() == seen.seen.size(), "a hit without a template, or another game");
    size_t differ = 0, at = 0;
    for (size_t i = 0; i < seen.seen.size(); i++) {
      if (seen.seen[i] != wanted.seen[i] && differ++ == 0) {
        at = i;
      }
    }
    unended += HitsWithoutEnd(DrawTemplateCounts::TheBook().TakeLine({})) != 0;
    if (differ != 0 && bad++ == 0) {
      first = "game " + std::to_string(seed) + ": " + std::to_string(differ) + " of " + std::to_string(seen.seen.size()) + " values differ, first " + std::to_string(at) +
              "; its steps (d: into a depth target alone):" + seen.story;
    }
    hits += seen.hits, depth_draws += seen.depth_draws, depth_hits += seen.depth_hits, looked += seen.seen.size();
  }
  std::printf("[gpu]     %-32s %u games, %llu hits, %llu draws into a depth target alone (%llu of them hits), %llu values compared, %lld hits without an end, %u games differ\n", name, count,
              static_cast<unsigned long long>(hits), static_cast<unsigned long long>(depth_draws), static_cast<unsigned long long>(depth_hits),
              static_cast<unsigned long long>(looked), static_cast<long long>(HitsWithoutEnd(DrawTemplateCounts::TheBook().TakeLine({}))), bad);
  Require(name, "games", bad == 0, std::to_string(bad) + " of " + std::to_string(count) + " games look different. " + first);
  Require(name, "hits", unended == 0, std::to_string(unended) + " games have a hit that was neither drawn nor given up");
  Require(name, "depth target alone", depth_hits > 2 * uint64_t{count}, std::to_string(depth_hits) + " draws into a depth target alone are hits");
  Require(name, "hits", hits > count && depth_draws > 5 * uint64_t{count}, "too few to say anything");
  const auto line = DrawTemplateCounts::TheBook().TakeLine({});
  Require(name, "check mode", !check || (line.find(" verify-diff=0/") != std::string::npos && line.find(" verify-diff=0/0 ") == std::string::npos), line);
  std::printf("[gpu]     %-32s ok\n", name);
}

} // namespace Libs::Graphics
