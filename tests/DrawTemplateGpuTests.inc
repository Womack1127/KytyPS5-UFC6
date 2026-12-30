// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// --draw-template-hit-only, at the end of this file: the pictures of draws that a template made.
//
// shader_recompiler_compute_tests --draw-template-only: the check mode of the draw template (KYTY_DRAW_TEMPLATE=1,
// KYTY_VERIFY_DRAW_TEMPLATE=1, KYTY_DESCRIPTOR_BUFFER=1) with the engine's own draws on a real driver (Mesa's software card
// will do). A draw is repeated until its template hits, then one thing in the template is made wrong, or a register changes
// that the template's key does not see. The next hit has to be counted in verify-diff= under the right name, by the check
// that is meant, and the draw behind it, with everything as before, must not. Included by ShaderRecompilerComputeTests.cpp
// behind CardMemoryGpuTests.inc, whose LogCapture it uses.
#include "graphics/host_gpu/renderer/drawTemplateCounts.h"

namespace Libs::Graphics {

struct DrawTemplateTestAccess {
  using Payload = RenderExecutor::DrawTemplatePayload;
  static void Draw(RenderExecutor &executor, CommandBuffer &command, const DrawIndexArgs &args) {
    executor.DrawIndex(0, command, args);
  }
  // The one valid entry that was used last.
  static Payload *Last(RenderExecutor &executor) {
    Payload *found = nullptr;
    uint32_t frame = 0;
    for (size_t i = 0; i < executor.m_draw_template_tags.size(); i++) {
      const auto &tag = executor.m_draw_template_tags[i];
      if (tag.valid != 0 && tag.last_frame >= frame) {
        frame = tag.last_frame;
        found = &executor.m_draw_template_payloads[i];
      }
    }
    return found;
  }
  static size_t Entries(const RenderExecutor &executor) {
    return static_cast<size_t>(std::ranges::count_if(executor.m_draw_template_tags,
                                                     [](const auto &tag) { return tag.valid != 0; }));
  }
  static uint64_t Bytes(const RenderExecutor &executor) {
    return executor.m_draw_template_tags.capacity() * sizeof(RenderExecutor::DrawTemplateTag) +
           executor.m_draw_template_payloads.capacity() * sizeof(Payload) +
           executor.m_draw_template_sightings.capacity() * sizeof(RenderExecutor::DrawTemplateSighting) +
           sizeof(DrawTemplateCounts::Thread);
  }
};

namespace {

// A draw with everything a template keeps: two color targets (slots 0 and 3), depth and stencil, a depth offset, a picture
// with its sampler, two buffers, and user data in push words.
class DrawTemplateScene {
public:
  static constexpr const char *Name = "DrawTemplate";
  static constexpr uint32_t Extent = 32;
  static constexpr uint64_t Base = 0x0000000208000000ull;
  static constexpr uint64_t Size = 0x100000;
  static constexpr uint64_t Constants = Base + 0x38000, Texture = Base + 0x40000, Written = Base + 0x50000;
  // Larger than what the engine binds as a copy: it goes to the card, and a template can keep it.
  static constexpr uint64_t Large = Base + 0x60000;
  static constexpr uint64_t LargeCorners = Large + 0x8004; // the vertex shader's corners once more, in it

  explicit DrawTemplateScene(GraphicContext &graphics)
      : context(graphics), scheduler(context.GetCommandScheduler()), executor(context.GetRenderExecutor()) {
    context.MapMemory(Base, Size);
    const std::array<uint16_t, 3> indices{0, 1, 2};
    std::memcpy(reinterpret_cast<void *>(Base + 0x30000), indices.data(), sizeof(indices));
    const std::array<float, 12> corners{-1, -1, 0, 0, 3, -1, 0, 0, -1, 3, 0, 0};
    std::memcpy(reinterpret_cast<void *>(Base + 0x34000), corners.data(), sizeof(corners));
    std::memcpy(reinterpret_cast<void *>(LargeCorners), corners.data(), sizeof(corners));
    for (uint32_t i = 0; i < 8 * 64; i++) { // 8 rows of 8; a row takes 256 bytes
      reinterpret_cast<float *>(Texture)[i] = 0.25f;
    }
    for (uint32_t i = 0; i < 16; i++) {
      reinterpret_cast<float *>(Constants)[i] = 0.5f + static_cast<float>(i);
      reinterpret_cast<float *>(Large)[i] = 0.125f;
    }
    Shaders();
    Registers();
    scheduler.Begin(registers, user_config, shaders);
  }
  ~DrawTemplateScene() {
    scheduler.Finish();
    BufferCacheTestAccess::ForgetGpuWrites(context.GetBufferCache(), Base, Size);
    context.UnmapMemory(Base, Size);
    scheduler.Finish();
  }

  void Draw() {
    DrawTemplateTestAccess::Draw(executor, scheduler.Current(),
                                 {.index_count = 3,
                                  .index_addr = reinterpret_cast<const void *>(Base + 0x30000),
                                  .instance_count = 1,
                                  .index_type_and_size = static_cast<uint32_t>(Prospero::IndexType::kIndex16)});
  }
  void Frame() { DrawMemoFlip(); }
  // The game writes its memory: the engine's fault handler says so before the bytes change.
  void Write(uint64_t address, float value) {
    (void)context.InvalidateMemory(address, sizeof(value));
    std::memcpy(reinterpret_cast<void *>(address), &value, sizeof(value));
  }
  // The user data of the pixel shader.
  void Buffer(uint32_t first, uint64_t address, uint32_t records) {
    const ShaderBufferResource buffer{{static_cast<u32>(address), static_cast<u32>(address >> 32u) | (4u << 16u), records,
                                       DstSel(4, 5, 6, 7) |
                                           (static_cast<u32>(Prospero::BufferFormat::k32Float) << 12u)}};
    for (u32 i = 0; i < 4; i++) {
      shaders.SetPsUserSgpr(first + i, buffer.fields[i], HW::UserSgprType::Vsharp);
    }
  }
  void Picture(uint64_t address) { // 8x8
    const std::array<u32, 8> texture{static_cast<u32>(address >> 8u),
                                     (static_cast<u32>(Prospero::BufferFormat::k32Float) << 20u) | ((7u & 3u) << 30u),
                                     (7u >> 2u) | (7u << 14u),
                                     DstSel(4, 4, 4, 4) | (static_cast<u32>(Prospero::ImageType::kColor2D) << 28u), 0, 0, 0, 0};
    for (u32 i = 0; i < 8; i++) {
      shaders.SetPsUserSgpr(i, texture[i], HW::UserSgprType::Unknown);
    }
  }
  void Corners(uint64_t address) {
    const ShaderBufferResource corners{{static_cast<u32>(address), static_cast<u32>(address >> 32u) | (16u << 16u), 3,
                                        DstSel(4, 5, 6, 7) |
                                            (static_cast<u32>(Prospero::BufferFormat::k32Float) << 12u)}};
    for (u32 i = 0; i < 4; i++) {
      shaders.SetGsUserSgpr(i, corners.fields[i], HW::UserSgprType::Vsharp);
    }
  }
  void Word(float value) { shaders.SetPsUserSgpr(20, std::bit_cast<u32>(value), HW::UserSgprType::Unknown); }
  // A register was written: the engine's shortcuts look again. With `key`, the template's key sees it, too.
  void Wrote(bool key) {
    HW::g_context_register_writes++;
    if (key) {
      registers.NoteRawWrite(0, ++m_writes);
    }
  }
  // Which pixel shader: with a second buffer that it reads or writes; ManyWords: one that it reads, and so much user data
  // together with the vertex shader's that push words have no room for it.
  enum class Second { None, Reads, Writes, ManyWords };
  void Pixel(Second second) {
    const auto many = static_cast<size_t>(second == Second::ManyWords);
    shaders.SetPsShaderBase(reinterpret_cast<uint64_t>(m_pixel[static_cast<size_t>(second)].data()));
    shaders.SetPsShaderResource2({.user_sgpr = static_cast<uint8_t>(many ? 32 : 21)});
    shaders.SetEsShaderBase(reinterpret_cast<uint64_t>(m_vertex[many].data()));
    shaders.SetGsShaderResource2({.user_sgpr = static_cast<uint8_t>(many ? 24 : 5)});
  }
  // The depth target: the first one or a second.
  void DepthTarget(bool second) {
    HW::DepthRenderTarget depth{};
    depth.z_info.format = Prospero::DepthFormat::kZ32F;
    depth.stencil_info.format = Prospero::StencilFormat::k8UInt;
    depth.stencil_info.htile_stencil_disabled = true;
    depth.z_read_base_addr = depth.z_write_base_addr = Base + (second ? 0x80000 : 0);
    depth.stencil_read_base_addr = depth.stencil_write_base_addr = Base + (second ? 0x90000 : 0x20000);
    depth.size = {static_cast<uint16_t>(Extent - 1), static_cast<uint16_t>(Extent - 1), true};
    registers.SetDepthRenderTarget(depth);
    Wrote(true);
  }

private:
  // The game's memory. (It goes after the engine's context.)
  struct Memory {
    Memory() {
      Require(Name, "memory",
              LibKernel::Memory::KernelAllocateDirectMemory(0, LibKernel::Memory::KernelGetDirectMemorySize(), Size, Size, 0,
                                                            &direct) == 0,
              "no memory");
      void *mapped = reinterpret_cast<void *>(Base);
      Require(Name, "memory",
              LibKernel::Memory::KernelMapDirectMemory(&mapped, Size, 0x3, 0x10, direct, Size) == 0 &&
                  mapped == reinterpret_cast<void *>(Base),
              "not mapped");
      std::memset(mapped, 0, Size);
    }
    ~Memory() {
      Require(Name, "memory", LibKernel::Memory::KernelMunmap(Base, Size) == 0 &&
                                  LibKernel::Memory::KernelReleaseDirectMemory(direct, Size) == 0,
              "not released");
    }
    int64_t direct = -1;
  } m_memory;

public:
  RenderContext context;
  CommandScheduler &scheduler;
  RenderExecutor &executor;
  HW::Context registers{};
  HW::UserConfig user_config{};
  HW::Shader shaders{};

private:
  void Shaders() {
    // Corner from the buffer in s8 to s11, depth from the user word s12.
    static ShaderUserData user_data{};
    for (size_t many = 0; many < m_vertex.size(); many++) {
      auto &code = m_vertex[many];
      code = {EncodeMubuf0(0x0d, 0, true, false), EncodeMubuf1(0, 2, 5), EncodeVop1(0x01, 4, 12)};
      for (u32 word = 13; many != 0 && word < 32; word++) { // and 19 words more
        code.push_back(EncodeVop2(0x03, 4, word, 4));
      }
      AppendVMovLiteral(&code, 6, 0x3f800000u);
      code.insert(code.end(), {EncodeExp0(0x0c, 0xf), EncodeExp1(0, 1, 4, 6), EncodeExp0(0x20, 0xf), EncodeExp1(0, 1, 4, 6)});
      AppendEnd(&code);
      ShaderMapUserData(reinterpret_cast<uint64_t>(code.data()),
                        {.type = Prospero::ShaderBinaryType::kGs,
                         .user_data = &user_data,
                         .code_size_bytes = static_cast<uint32_t>(code.size() * sizeof(u32))});
    }
    // Red from the picture (s0 to s7, sampler s8 to s11), green from a buffer (s12 to s15), blue from the user word s20;
    // the second buffer is in s16 to s19.
    for (size_t i = 0; i < m_pixel.size(); i++) {
      auto &code = m_pixel[i];
      AppendVMovLiteral(&code, 20, 0x3f000000u);
      AppendVMovLiteral(&code, 21, 0x3f000000u);
      AppendVMovU32(&code, 30, 0);
      code.insert(code.end(), {EncodeMimg0(0x27, 1), EncodeMimg1(0, 20, 0, 2), EncodeMubuf0(0x0c), EncodeMubuf1(1, 3, 30),
                               EncodeVop1(0x01, 2, 20)});
      if (i == static_cast<size_t>(Second::Reads) || i == static_cast<size_t>(Second::ManyWords)) {
        code.insert(code.end(), {EncodeMubuf0(0x0c), EncodeMubuf1(3, 4, 30), EncodeVop2(0x03, 2, Vgpr(2), 3)});
        for (u32 word = 21; i == static_cast<size_t>(Second::ManyWords) && word < 32; word++) {
          code.push_back(EncodeVop2(0x03, 2, word, 2));
        }
      } else if (i == static_cast<size_t>(Second::Writes)) {
        code.insert(code.end(), {EncodeMubuf0(0x1c), EncodeMubuf1(2, 4, 30)});
      }
      AppendVMovLiteral(&code, 3, 0x3f800000u);
      code.insert(code.end(), {EncodeExp0(0x00, 0xf, false), EncodeExp1(0, 1, 2, 3), EncodeExp0(0x03, 0xf),
                               EncodeExp1(0, 1, 2, 3)});
      AppendEnd(&code);
      ShaderMapUserData(reinterpret_cast<uint64_t>(code.data()),
                        {.type = Prospero::ShaderBinaryType::kPs,
                         .code_size_bytes = static_cast<uint32_t>(code.size() * sizeof(u32))});
    }
    Corners(Base + 0x34000);
    for (u32 i = 4; i < 24; i++) {
      shaders.SetGsUserSgpr(i, i == 4 ? 0x3f000000u : 0u, HW::UserSgprType::Unknown);
    }
    for (u32 i = 21; i < 32; i++) {
      shaders.SetPsUserSgpr(i, 0, HW::UserSgprType::Unknown);
    }
    Picture(Texture);
    for (u32 i = 0; i < 4; i++) {
      shaders.SetPsUserSgpr(8 + i, 0, HW::UserSgprType::Unknown);
    }
    Buffer(12, Large + 4, 0x3000);
    Buffer(16, Written, 16);
    Word(0.75f);
    Pixel(Second::None);
  }
  void Registers() {
    registers.SetViewportTransformControl(0x300);
    registers.SetViewportScaleOffset(0, Extent / 2, Extent / 2, Extent / 2, Extent / 2, 1, 0);
    registers.SetViewportZMax(0, 1);
    registers.SetScreenScissor(0, 0, Extent, Extent);
    registers.SetWindowScissor(0, 0, Extent, Extent, false);
    registers.SetGenericScissor(0, 0, Extent, Extent, false);
    registers.SetViewportScissor(0, 0, 0, Extent, Extent, false);
    registers.SetRenderTargetMask(0xf00f);
    registers.SetShaderMask(0xf00f);
    registers.SetPsInControl(0x8001);
    registers.SetPsInputEna(2);
    registers.SetPsInputAddr(2);
    for (const auto slot : {0u, 3u}) {
      registers.SetColorBase(slot, {.addr = Base + (slot == 0 ? 0x10000 : 0x18000)});
      registers.SetColorInfo(slot, {.format = Prospero::ChannelLayout::k32_32_32_32,
                                    .channel_type = Prospero::ChannelType::kFloat,
                                    .channel_order = Prospero::ChannelOrder::kStandard});
      registers.SetColorAttrib2(slot, {.height = Extent - 1, .width = Extent - 1});
      registers.SetColorAttrib3(slot, {.tile_mode = Prospero::TileMode::kLinear, .dimension = 1});
      registers.SetTargetOutputMode(slot, 4);
    }
    DepthTarget(false);
    Depth(true);
    registers.SetStencilControl({3, 3, 3, 4, 4, 4});
    registers.SetStencilMask({0x80, 0x0f, 0x80, 1, 0x80, 0x0f, 0x80, 1});
    registers.SetModeControl({.poly_offset_front_enable = true, .poly_offset_back_enable = true});
    registers.SetPolyOffset({.clamp = 0.5f, .front_scale = 16, .front_offset = 2, .back_scale = 16, .back_offset = 2});
    user_config.SetPrimitiveType(Prospero::PrimitiveType::kTriList);
  }

public:
  void Depth(bool stencil) {
    HW::DepthControl control{};
    control.z_enable = control.z_write_enable = true;
    control.zfunc = control.stencilfunc = control.stencilfunc_bf = static_cast<uint8_t>(vk::CompareOp::eAlways);
    control.stencil_enable = control.backface_enable = stencil;
    registers.SetDepthControl(control);
    Wrote(true);
  }

private:
  std::array<std::vector<u32>, 2> m_vertex;
  std::array<std::vector<u32>, 4> m_pixel;
  uint32_t m_writes = 0;
};

uint64_t LineNumber(const std::string &line, std::string_view name) {
  const auto at = line.find(name);
  return at == std::string::npos ? 0 : std::strtoull(line.c_str() + at + name.size(), nullptr, 10);
}

} // namespace

void CheckDrawTemplate(VulkanHarness &vulkan) {
  using namespace DrawTemplateCounts;
  using Payload = DrawTemplateTestAccess::Payload;
  constexpr const char *name = DrawTemplateScene::Name;
  auto graphics = std::make_unique<GraphicContext>();
  vulkan.OwnContext(*graphics);
  uint64_t hits = 0;
  uint64_t compared = 0;
  {
    DrawTemplateScene scene(*graphics);
    auto &executor = scene.executor;
    auto &book = TheBook();
    LogCapture log("draw-template");
    size_t read = 0;
    const auto fresh = [&] { // what was printed since the last look
      auto lines = log.Lines();
      std::vector<std::string> result(lines.begin() + static_cast<std::ptrdiff_t>(read), lines.end());
      read = lines.size();
      return result;
    };
    std::string line = book.TakeLine({});
    // Draws once and says what this one draw added to verify-diff, by name.
    struct Seen {
      bool hit = false;
      uint64_t differ = 0;
      std::map<std::string, uint64_t> names;
      std::vector<std::string> what;
      std::string line;
    };
    const auto draw = [&] {
      const auto before = line;
      scene.Draw();
      Seen seen;
      line = seen.line = book.TakeLine({});
      seen.hit = line.find(" hits=1/1 ") != std::string::npos;
      hits += seen.hit ? 1u : 0u;
      seen.differ = LineNumber(line, "verify-diff=") - LineNumber(before, "verify-diff=");
      for (const char *diff : DiffNames) {
        const auto field = std::string(" ") + diff + "=";
        const auto from = [&](const std::string &text) {
          const auto part = text.find(" | diff:");
          return part == std::string::npos ? 0 : LineNumber(text.substr(part), field);
        };
        if (const auto more = from(line) - from(before); more != 0) {
          seen.names[diff] = more;
        }
      }
      seen.what = fresh();
      return seen;
    };
    const auto fail = [&](const char *step, const Seen &seen, const std::string &why) {
      (void)log.End();
      std::printf("%s: %s\n%s", step, why.c_str(), seen.line.c_str());
      for (const auto &text : seen.what) {
        std::printf("  %s\n", text.c_str());
      }
      Require(name, step, false, why);
    };
    // The draw as it is now, until a template of its own hits, without a difference.
    const auto settle = [&](const char *step) {
      Seen seen;
      for (int i = 0; i < 6; i++) {
        scene.Frame();
        seen = draw();
        if (seen.differ != 0) {
          fail(step, seen, "a difference where there is none");
        }
        if (i > 1 && seen.hit) {
          return;
        }
      }
      fail(step, seen, "the template never hits");
    };
    const auto quiet = [&](const char *step) {
      const auto seen = draw();
      if (!seen.hit || seen.differ != 0) {
        fail(step, seen, seen.hit ? "a difference where there is none" : "no hit");
      }
    };
    // One wrong thing. `diff` alone has to rise, and the check called `what` has to be the one that saw it.
    const auto wrong = [&](Diff diff, const char *what, const std::function<void()> &make, const std::function<void()> &undo) {
      make();
      const auto seen = draw();
      undo();
      if (!seen.hit) {
        fail(what, seen, "no hit");
      }
      if (seen.differ == 0 || seen.names.size() != 1 || !seen.names.contains(DiffNames[diff]) ||
          seen.names.at(DiffNames[diff]) != seen.differ) {
        fail(what, seen, std::string("not counted under ") + DiffNames[diff] + " alone");
      }
      const auto text = std::string(": ") + DiffNames[diff] + ": " + what + " (";
      if (std::ranges::none_of(seen.what, [&](const auto &printed) { return printed.find(text) != std::string::npos; })) {
        fail(what, seen, "the check that is meant did not see it");
      }
      compared++;
      quiet("as before"); // Nothing is left of it.
    };
    // The same, by a change in the template itself.
    const auto stored = [&](Diff diff, const char *what, const std::function<void(Payload &)> &make) {
      auto *const payload = DrawTemplateTestAccess::Last(executor);
      Require(name, what, payload != nullptr, "no template");
      const auto kept = std::make_unique<Payload>(*payload);
      wrong(diff, what, [&] { make(*payload); }, [&] { *payload = *kept; });
    };

    // --- One draw, the first time, the second (its template is made), the third (it hits).
    auto seen = draw();
    Require(name, "first draw", !seen.hit && seen.line.find(" miss: no-entry=1 ") != std::string::npos, "first draw: " + seen.line);
    scene.Frame();
    seen = draw();
    Require(name, "second draw", !seen.hit && seen.line.find(" entries=1 ") != std::string::npos, "second draw: " + seen.line);
    scene.Frame();
    seen = draw();
    Require(name, "third draw", seen.hit && seen.differ == 0 && seen.line.find(" verify-diff=0/1 ") != std::string::npos &&
                                    seen.line.find(" | diff: none | ") != std::string::npos,
            "third draw: " + seen.line);
    char memory[64];
    std::snprintf(memory, sizeof(memory), " | tables=1 MiB=%.1f\n",
                  static_cast<double>(DrawTemplateTestAccess::Bytes(executor)) / 1048576.0);
    Require(name, "memory", seen.line.ends_with(memory), seen.line + " wanted" + memory);
    {
      const auto &payload = *DrawTemplateTestAccess::Last(executor);
      Require(name, "scene",
              payload.color_count == 2 && payload.has_depth && payload.dynamic_state.depth_bias == VK_TRUE &&
                  payload.dynamic_state.stencil_test == VK_TRUE && payload.dynamic_state.color_write_count == 4 &&
                  payload.stage_count == 2 && payload.stages[1].image_count == 1 && payload.stages[1].buffer_count == 1 &&
                  seen.line.find(" | buf: kept=1 ") != std::string::npos,
              "the draw does not have all that is to be compared: " + seen.line);
    }

    // --- The dynamic state. First by registers that the key does not see: the normal way draws with the new value while the
    // template still hits with the old one.
    auto &registers = scene.registers;
    const auto unseen = [&](Diff diff, const char *what, const std::function<void()> &make, const std::function<void()> &undo) {
      wrong(diff, what, [&] { make(); scene.Wrote(false); }, [&] { undo(); scene.Wrote(false); });
    };
    const auto offset = registers.GetPolyOffset();
    const auto other_offset = [&](auto change) {
      unseen(DiffBias, "depth bias", [&] { auto next = offset; change(next); registers.SetPolyOffset(next); },
             [&] { registers.SetPolyOffset(offset); });
    };
    other_offset([](HW::PolyOffset &o) { o.front_offset = 4; });
    other_offset([](HW::PolyOffset &o) { o.clamp = 0.25f; });
    other_offset([](HW::PolyOffset &o) { o.front_scale = 32; });
    unseen(DiffState, "blend constants", [&] { registers.SetBlendColor({0.5f, 0, 0, 0}); }, [&] { registers.SetBlendColor({}); });
    unseen(DiffState, "viewport", [&] { registers.SetViewportScaleOffset(0, 8, 16, 16, 16, 1, 0); },
           [&] { registers.SetViewportScaleOffset(0, 16, 16, 16, 16, 1, 0); });
    unseen(DiffState, "scissor", [&] { registers.SetViewportScissor(0, 0, 0, 16, 16, false); },
           [&] { registers.SetViewportScissor(0, 0, 0, 32, 32, false); });
    const auto mode = registers.GetModeControl();
    unseen(DiffState, "depth bias on", [&] { registers.SetModeControl({}); }, [&] { registers.SetModeControl(mode); });
    const auto masks = registers.GetStencilMask();
    unseen(DiffStencil, "stencil front", [&] { auto next = masks; next.stencil_writemask = 0x40; registers.SetStencilMask(next); },
           [&] { registers.SetStencilMask(masks); });
    // The rest by the template's own numbers.
    stored(DiffState, "line width", [](Payload &p) { p.dynamic_state.line_width = 2.0f; });
    stored(DiffState, "depth test", [](Payload &p) { p.dynamic_state.depth_test = VK_FALSE; });
    stored(DiffState, "depth test", [](Payload &p) { p.dynamic_state.depth_write = VK_FALSE; });
    stored(DiffState, "depth test", [](Payload &p) { p.dynamic_state.depth_compare = vk::CompareOp::eLess; });
    stored(DiffState, "stencil test on", [](Payload &p) { p.dynamic_state.stencil_test = VK_FALSE; });
    stored(DiffState, "dynamic state is not there", [](Payload &p) { p.dynamic_state.valid = false; });
    for (uint32_t i = 0; i < 3; i++) {
      stored(DiffBias, "depth bias", [&](Payload &p) { p.dynamic_state.bias[i] += 1.0f; });
    }
    const std::array<std::function<void(vk::StencilOpState &)>, 7> stencil{
        [](auto &s) { s.failOp = vk::StencilOp::eInvert; },   [](auto &s) { s.passOp = vk::StencilOp::eInvert; },
        [](auto &s) { s.depthFailOp = vk::StencilOp::eInvert; }, [](auto &s) { s.compareOp = vk::CompareOp::eNever; },
        [](auto &s) { s.compareMask ^= 1u; },                 [](auto &s) { s.writeMask ^= 1u; },
        [](auto &s) { s.reference ^= 1u; }};
    for (const auto &change : stencil) {
      stored(DiffStencil, "stencil front", [&](Payload &p) { change(p.dynamic_state.stencil[0]); });
    }
    stored(DiffStencil, "stencil back", [&](Payload &p) { stencil[5](p.dynamic_state.stencil[1]); });
    stored(DiffMask, "color write", [](Payload &p) { p.dynamic_state.color_write[3] = VK_FALSE; });
    stored(DiffMask, "color write", [](Payload &p) { p.dynamic_state.color_write[1] = VK_TRUE; });
    stored(DiffMask, "color write", [](Payload &p) { p.dynamic_state.color_write_count = 3; });

    // --- What the shaders get.
    // The memory offset of the pixel shader's buffer goes out as a part of a push word, next to words that are read anew.
    stored(DiffPush, "push word", [](Payload &p) { p.stages[1].buffers[0].buffer_offset ^= 4u; });
    stored(DiffDesc, "descriptor hash", [](Payload &p) { p.set0_hash.first ^= 1u; });
    stored(DiffDesc, "descriptor hash", [](Payload &p) { p.set1_hash.second ^= 1u; });
    stored(DiffDesc, "descriptor size", [](Payload &p) { p.set1_aligned += 64u; });
    stored(DiffWrite, "write stages", [](Payload &p) {
      p.has_shader_write = 1;
      p.write_stages = vk::PipelineStageFlagBits::eFragmentShader;
    });
    stored(DiffImage, "image range", [](Payload &p) { p.stages[1].images[0].range.level_count = 2; });
    // (The bytes keep the layout of the normal way: only the layout that a hit would ask for is wrong.)
    stored(DiffImage, "image layout asked for", [](Payload &p) { p.stages[1].images[0].flags |= 0x01u; });
    stored(DiffImage, "image", [](Payload &p) { p.stages[1].images[0].view = p.colors[0].view; });

    stored(DiffImage, "image count", [](Payload &p) { p.stages[1].image_count = 0; });

    // --- The targets.
    stored(DiffTarget, "rt-size", [](Payload &p) { p.render_state.width--; });
    stored(DiffTarget, "rt-count", [](Payload &p) { p.render_state.num_layers++; });
    stored(DiffTarget, "rt-color-attachment", [](Payload &p) { p.render_state.color_attachments[0].is_clear = true; });
    stored(DiffTarget, "rt-color-attachment", [](Payload &p) {
      p.render_state.color_attachments[3].image_view = p.render_state.color_attachments[0].image_view;
    });
    stored(DiffTarget, "rt-depth-attachment", [](Payload &p) { p.render_state.depth_stencil_attachment.depth_clear = true; });
    stored(DiffTarget, "color target", [](Payload &p) { p.colors[1].target_slot = 2; });
    stored(DiffTarget, "color target", [](Payload &p) { // the other one's picture, with all that says that it is up to date
      p.colors[0].image_id = p.colors[1].image_id;
      p.colors[0].range_gen = p.colors[1].range_gen;
      p.colors[0].view_gen = p.colors[1].view_gen;
    });
    stored(DiffTarget, "color target range", [](Payload &p) { p.colors[0].range.layer_count = 2; });
    stored(DiffTarget, "color target layout", [](Payload &p) { p.colors[0].layout = vk::ImageLayout::eGeneral; });
    stored(DiffTarget, "color targets", [](Payload &p) { p.color_count = 1; });
    stored(DiffTarget, "depth target range", [](Payload &p) { p.depth_info.desc.view_info.layer_count = 2; });
    stored(DiffTarget, "depth target layout", [](Payload &p) { p.depth_layout = vk::ImageLayout::eGeneral; });
    stored(DiffTarget, "depth target layout", [](Payload &p) { p.depth_access = vk::AccessFlagBits2::eDepthStencilAttachmentRead; });
    stored(DiffTarget, "depth target there", [](Payload &p) { p.has_depth = 0; });

    { // Another depth target: the draw has a template with that one first.
      scene.DepthTarget(true);
      settle("another depth target");
      const auto other = std::make_unique<Payload>(*DrawTemplateTestAccess::Last(executor));
      scene.DepthTarget(false);
      settle("the first depth target");
      stored(DiffTarget, "depth target", [&](Payload &p) {
        p.depth_info = other->depth_info;
        p.depth_range_gen = other->depth_range_gen;
        p.depth_view_gen = other->depth_view_gen;
        p.depth_htile_download_gen = other->depth_htile_download_gen;
      });
    }
    { // Another picture, in the same way.
      scene.Picture(DrawTemplateScene::Texture + 0x1000);
      settle("another picture");
      const auto other = DrawTemplateTestAccess::Last(executor)->stages[1].images[0];
      scene.Picture(DrawTemplateScene::Texture);
      settle("the first picture");
      const auto take = [&](Payload &p) {
        auto &image = p.stages[1].images[0];
        image.found_id = other.found_id;
        image.bound_id = other.bound_id;
        image.range_gen = other.range_gen;
        image.view_gen = other.view_gen;
      };
      stored(DiffImage, "image", take);
      (void)vulkan.ReadCachedTexel(name, scene.context, other.bound_id); // moves it into another layout
      settle("the first picture again");
      stored(DiffImage, "image-layout", take);
    }
    // Blocks that the check cannot build for the normal way: that is no "all the same".
    auto &layout = DrawTemplateTestAccess::Last(executor)->pipeline->db_set1_layout;
    const auto layout_size = layout.size;
    wrong(DiffDesc, "descriptors cannot be compared", [&] { layout.size = 1024; }, [&] { layout.size = layout_size; });
    // The descriptors' bytes (the stored hash fits them, so the bytes alone are wrong).
    stored(DiffDesc, "descriptor-bytes-set1", [&](Payload &p) {
      p.set1_bytes[p.stages[1].buffers[0].db_offset + 8u] ^= 0x40u;
      p.set1_hash = DescriptorHeap::HashDescriptorBlock(p.pipeline->pixel_set_layout, {p.set1_bytes.data(), p.set1_size});
    });

    // --- What must stay quiet: all that a game changes from draw to draw, each new template on its way to its first hit, too.
    const auto rest = [&](const char *step) {
      const auto after = draw();
      if (after.differ != 0) {
        fail(step, after, "a difference where there is none");
      }
      return after.hit;
    };
    using Second = DrawTemplateScene::Second;
    for (uint32_t i = 0; i < 40; i++) {
      scene.Word(static_cast<float>(i)); // user data
      scene.Buffer(12, DrawTemplateScene::Constants + (i % 8u) * 4u, 4); // a buffer that moves
      if (i % 3u == 0) {
        scene.Write(DrawTemplateScene::Constants + (i % 16u) * 4u, static_cast<float>(i)); // new bytes: bound as a copy
      }
      if (i % 10u == 9) {
        scene.scheduler.Finish(); // another submission
      }
      if (i % 4u == 3) {
        scene.Frame();
      }
      Require(name, "moving draw", rest("moving draw"), "no hit");
    }
    scene.Buffer(12, DrawTemplateScene::Constants + 4, 4);
    // The first buffer is bound as a copy of its new bytes, at an offset of its own (0). The second is larger than a copy may
    // be and lies over it: binding it brings all these bytes to the card, so behind the draw the first one is there, too, 4
    // bytes behind an aligned address. Another place and another push word, but the same bytes: no difference.
    scene.Buffer(12, DrawTemplateScene::Large + 4, 4);
    scene.Buffer(16, DrawTemplateScene::Large, 0x3000);
    // (The same for the vertex shader's buffer, whose words are the ones that go into the small table.)
    scene.Corners(DrawTemplateScene::LargeCorners);
    for (const auto pixel : {Second::Reads, Second::ManyWords}) { // all user data as push words, or a part in a small table
      const bool table = pixel == Second::ManyWords;
      scene.Pixel(pixel);
      settle("two buffers");
      const auto &stages = DrawTemplateTestAccess::Last(executor)->stages;
      Require(name, "small table", (stages[0].has_shader_data != 0) == table && stages[1].has_shader_data == 0,
              "the user data goes another way than this test wants");
      const char *const step = table ? "copies against the buffer itself, small table" : "copies against the buffer itself";
      for (uint32_t i = 0; i < 12; i++) {
        scene.Write(DrawTemplateScene::Large + 4 + (i % 4u) * 4u, static_cast<float>(i));
        scene.Write(DrawTemplateScene::LargeCorners + 8, static_cast<float>(i)); // (a value that the shader does not use)
        Require(name, step, rest(step), "no hit");
      }
      settle("two buffers at rest");
      stored(DiffPush, table ? "upload-content" : "push word", [](Payload &p) { p.stages[0].buffers[0].buffer_offset ^= 4u; });
      stored(DiffPush, "push word", [](Payload &p) { p.stages[1].buffers[0].buffer_offset ^= 4u; });
    }
    scene.Corners(DrawTemplateScene::Base + 0x34000);
    // A shader that writes memory: a hit notes its stage, and the check wants it.
    scene.Pixel(Second::Writes);
    scene.Buffer(12, DrawTemplateScene::Constants, 16);
    scene.Buffer(16, DrawTemplateScene::Written, 16);
    settle("a shader that writes");
    stored(DiffWrite, "write stages", [](Payload &p) { p.write_stages = vk::PipelineStageFlagBits::eVertexShader; });
    auto *const other_pipeline = DrawTemplateTestAccess::Last(executor)->pipeline;
    // No stencil test: its operations do not reach the card, so they are no difference.
    scene.Pixel(Second::None);
    scene.Depth(false);
    settle("without stencil");
    DrawTemplateTestAccess::Last(executor)->dynamic_state.stencil[0].writeMask ^= 1u;
    quiet("stencil operations that are switched off");
    stored(DiffPipe, "pipeline", [&](Payload &p) {
      p.pipeline = other_pipeline;
      p.pipeline_handle = other_pipeline->pipeline;
    });

    const auto last = book.TakeLine({});
    Require(name, "entries", LineNumber(last, " entries=") == DrawTemplateTestAccess::Entries(executor), last);
    Require(name, "checked", LineNumber(last, "verify-diff=" + std::to_string(LineNumber(last, "verify-diff=")) + "/") == hits,
            last + " hits: " + std::to_string(hits));
    (void)log.End();
    std::printf("%s", last.c_str());
  }
  // The scene is gone, and its table with it. What it counted is not.
  const auto after = TheBook().TakeLine({});
  Require(name, "end", after.find(" entries=0 ") != std::string::npos && after.ends_with(" | tables=0 MiB=0.0\n") &&
                           LineNumber(after, "verify-diff=") != 0,
          after);
  while (CardMemory::GiveBackKept(graphics->allocator, {GiveBack::Most, 0}, UINT64_MAX).entries != 0) {
  }
  graphics->DestroyAllocator();
  std::printf("[gpu]     %-32s ok (%llu differences found, %llu hits)\n", name, static_cast<unsigned long long>(compared),
              static_cast<unsigned long long>(hits));
}

// The same scene without the check mode: a hit records the draw by itself. Its picture has to be the one of the normal way,
// also with other user data and other bytes in a buffer, and the line counts these draws. (--draw-template-hit-only)
void CheckDrawTemplateHit(VulkanHarness &vulkan) {
  using namespace DrawTemplateCounts;
  constexpr const char *name = "DrawTemplateHit";
  auto graphics = std::make_unique<GraphicContext>();
  vulkan.OwnContext(*graphics);
  {
    DrawTemplateScene scene(*graphics);
    auto &book = TheBook();
    const auto picture = [&](const char *step, float green, float blue) {
      const auto *const payload = DrawTemplateTestAccess::Last(scene.executor);
      Require(name, step, payload != nullptr, "no template");
      for (uint32_t target = 0; target < 2; target++) {
        const auto pixels = vulkan.ReadCachedTexel(name, scene.context, payload->colors[target].image_id, {},
                                                   {DrawTemplateScene::Extent, DrawTemplateScene::Extent, 1});
        const std::array<float, 4> wanted{0.25f, green, blue, 1.0f};
        for (size_t i = 0; i < pixels.size(); i++) {
          Require(name, step, std::bit_cast<float>(pixels[i]) == wanted[i % 4],
                  "target " + std::to_string(target) + ", value " + std::to_string(i) + ": " +
                      std::to_string(std::bit_cast<float>(pixels[i])) + " in place of " + std::to_string(wanted[i % 4]));
        }
      }
    };
    const auto draw = [&](bool hit, const char *step) {
      scene.Draw();
      const auto line = book.TakeLine({});
      Require(name, step, (line.find(" hits=1/1 ") != std::string::npos) == hit, line);
      Require(name, step, line.find(" verify-diff=0/0 ") != std::string::npos && line.find("diff:") == std::string::npos, line);
    };
    draw(false, "first draw");
    scene.Frame();
    scene.Word(0.5f);
    draw(false, "second draw");
    picture("the normal way", 0.125f, 0.5f);
    for (uint32_t i = 0; i < 20; i++) {
      const auto value = static_cast<float>(i);
      scene.Frame();
      scene.Word(value);
      if (i % 2u == 1) {
        scene.Write(DrawTemplateScene::Large + 4, value + 100.0f);
      }
      draw(true, "hit");
      draw(true, "hit in the same pass");
      picture("hit", i == 0 ? 0.125f : static_cast<float>(i % 2u == 1 ? i : i - 1) + 100.0f, value);
    }
    scene.Pixel(DrawTemplateScene::Second::Writes);
    for (uint32_t i = 0; i < 4; i++) {
      scene.Frame();
      scene.Word(static_cast<float>(i));
      draw(i > 1, "a shader that writes");
    }
    picture("a shader that writes", 119.0f, 3.0f);
  }
  while (CardMemory::GiveBackKept(graphics->allocator, {GiveBack::Most, 0}, UINT64_MAX).entries != 0) {
  }
  graphics->DestroyAllocator();
  std::printf("[gpu]     %-32s ok\n", name);
}

} // namespace Libs::Graphics
