// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// --draw-template-hit-only: the pictures of draws that a template made, and of the normal draws behind them.
// --draw-template-fork-only: the same with Multi-thread rendering's workers and on their lanes. --draw-template-fork-check-only:
// with the check mode as well.
// --descriptor-buffer-only: descriptor buffers alone (KYTY_DESCRIPTOR_BUFFER=1 without a template). All at the end of this file.
//
// shader_recompiler_compute_tests --draw-template-only: the check mode of the draw template (KYTY_DRAW_TEMPLATE=1,
// KYTY_VERIFY_DRAW_TEMPLATE=1, KYTY_DESCRIPTOR_BUFFER=1) with the engine's own draws on a real driver (Mesa's software card
// will do). A draw is repeated until its template hits, then one thing in the template is made wrong, or a register changes
// that the template's key does not see. The next hit has to be counted in verify-diff= under the right name, by the check
// that is meant, and the draw behind it, with everything as before, must not. Included by ShaderRecompilerComputeTests.cpp
// behind CardMemoryGpuTests.inc, whose LogCapture it uses.
#include "common/debugCounters.h"
#include "graphics/guest_gpu/command_processor/commandProcessor.h"
#include "graphics/guest_gpu/command_processor/drawForker.h"
#include "graphics/host_gpu/renderer/drawTemplateCounts.h"
#include "graphics/host_gpu/renderer/forkJoin.h"
#include "graphics/host_gpu/renderer/frameCensus.h"
#include "graphics/host_gpu/renderer/lastWork.h"
#include "graphics/host_gpu/renderer/pipeline/drawSpeculation.h"

namespace Libs::Graphics {

// Switches of the check mode for this test (renderDraw.cpp).
extern bool g_draw_template_keeps_dirty;
extern void (*g_draw_template_leaves_wrong)(CommandBuffer::GraphicsState &left, const CommandBuffer::GraphicsState &before);

struct DrawTemplateTestAccess {
  using Payload = RenderExecutor::DrawTemplatePayload;
  static void Draw(RenderExecutor &executor, CommandBuffer &command, const DrawIndexArgs &args) {
    executor.DrawIndex(0, command, args);
  }
  static void DrawAuto(RenderExecutor &executor, CommandBuffer &command, const DrawAutoArgs &args) {
    executor.DrawAuto(0, command, args);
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
  // The table forgets its draws: each one goes the normal way next, and has to be seen in two frames again.
  static void Forget(RenderExecutor &executor) {
    for (auto &tag : executor.m_draw_template_tags) {
      tag.valid = 0;
    }
    std::ranges::fill(executor.m_draw_template_sightings, RenderExecutor::DrawTemplateSighting{});
  }
  // The targets of the last normal draw: colors of slots 0 and 3, depth.
  static std::array<ImageId, 3> Targets(const RenderExecutor &executor) {
    return {executor.m_color_target_sources[0].view_image, executor.m_color_target_sources[3].view_image,
            executor.m_depth_target_source.view_image};
  }
  // What DrawForker does with a lane's executor.
  static void BeginJob(RenderExecutor &executor) { executor.BeginForkTemplates(); }
  static void ForgetJob(RenderExecutor &executor) { executor.ForgetForkTemplates(); }
  static void Abort(RenderExecutor &executor) { executor.AbortForkDraw(); }
  static void BeginLane(RenderExecutor &lane, const RenderExecutor &own) {
    lane.TakeStreamState(own);
    lane.SeedForkTargets(own);
  }
  // How many pending writes hold that address.
  static size_t Pending(const RenderExecutor &executor, uint64_t address) {
    return static_cast<size_t>(std::ranges::count_if(executor.m_pending_writes, [address](const auto &write) {
      return write.begin <= address && address < write.end;
    }));
  }
  static void EndLane(RenderExecutor &own, const RenderExecutor &lane) { own.TakeStreamState(lane); }
  static void Reclaim(DescriptorHeap &heap, uint64_t tick) { heap.ReclaimDescriptorBuffer(tick); }
  static void ForgetTargets(RenderExecutor &executor) { executor.m_draw_chain.valid = false; }
  static uint64_t ImageSet(const TextureCache &cache) { return cache.ImageSetGeneration(); }
  static size_t Tables(const RenderExecutor &executor) { return executor.m_draw_template_tags.empty() ? 0u : 1u; }
  static vk::DeviceSize RingBytes(const DescriptorHeap &heap) { return heap.m_db_capacity; }
  static uint64_t RingUsed(const DescriptorHeap &heap) { return heap.m_db_total_alloc; }
  static uint64_t RingGrowths(const DescriptorHeap &heap) { return heap.m_db_stats.ring_grows; }
  // How often a draw or step told the card where its sets are, and how often it left that out.
  static uint64_t Sent(const DescriptorHeap &heap) { return heap.m_db_stats.offset_binds_emitted; }
  static uint64_t LeftOut(const DescriptorHeap &heap) { return heap.m_db_stats.offset_binds_skipped; }
  // KYTY_VERIFY_DESCRIPTOR_BUFFER=1: draws and steps compared, and what differed.
  static uint64_t Verified(const DescriptorHeap &heap) { return heap.m_db_stats.verified; }
  static auto Differences(const DescriptorHeap &heap) { return heap.m_db_stats.diffs; }
  static auto &BufferDescriptors(DescriptorHeap &heap) { return heap.m_buf_desc_cache; }
  static auto &PictureDescriptors(DescriptorHeap &heap) { return heap.m_img_desc_cache; }
  static auto &SamplerDescriptors(DescriptorHeap &heap) { return heap.m_smp_desc_cache; }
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
  static constexpr uint64_t Size = 0x400000; // (Behind the first 0x100000: DepthTargetGames.inc.)
  static constexpr uint64_t Constants = Base + 0x38000, Texture = Base + 0x40000, Written = Base + 0x50000;
  // Larger than what the engine binds as a copy: it goes to the card, and a template can keep it.
  static constexpr uint64_t Large = Base + 0x60000;
  static constexpr uint64_t LargeCorners = Large + 0x8004; // the vertex shader's corners once more, in it
  static constexpr uint64_t OtherIndices = Base + 0x30100, SmallCorners = Base + 0x34100, OtherTexture = Texture + 0x2000;
  static constexpr uint64_t OtherTarget = Base + 0xa0000;
  uint64_t indices = Base + 0x30000;

  // `fork`: as with Multi-thread rendering, commands are recorded by a thread of their own, and there are lanes for workers.
  explicit DrawTemplateScene(GraphicContext &graphics, bool fork = false)
      : context(graphics), scheduler(context.GetCommandScheduler()), executor(context.GetRenderExecutor()) {
    if (fork) {
      if (!Config::AsyncSubmitEnabled()) {
        scheduler.EnableAsyncSubmit();
      }
      Require(Name, "record thread", CommandRecordingDeferred(), "commands are not recorded by their own thread");
      g_fork_on = g_fork_read_only = true;
      context.EnsureForkResources(ForkLanes);
    }
    context.MapMemory(Base, Size);
    const std::array<uint16_t, 3> indices{0, 1, 2};
    std::memcpy(reinterpret_cast<void *>(Base + 0x30000), indices.data(), sizeof(indices));
    const std::array<float, 12> corners{-1, -1, 0, 0, 3, -1, 0, 0, -1, 3, 0, 0};
    std::memcpy(reinterpret_cast<void *>(Base + 0x34000), corners.data(), sizeof(corners));
    std::memcpy(reinterpret_cast<void *>(LargeCorners), corners.data(), sizeof(corners));
    // For draws that differ in one thing: other indices, a smaller triangle, another picture.
    const std::array<uint16_t, 3> other_indices{0, 1, 1};
    std::memcpy(reinterpret_cast<void *>(OtherIndices), other_indices.data(), sizeof(other_indices));
    const std::array<float, 12> small{-1, -1, 0, 0, 1, -1, 0, 0, -1, 1, 0, 0};
    std::memcpy(reinterpret_cast<void *>(SmallCorners), small.data(), sizeof(small));
    std::fill_n(reinterpret_cast<float *>(OtherTexture), 8 * 64, 0.625f);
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

  [[nodiscard]] DrawIndexArgs Args() const {
    return {.index_count = 3,
            .index_addr = reinterpret_cast<const void *>(indices),
            .instance_count = 1,
            .index_type_and_size = static_cast<uint32_t>(Prospero::IndexType::kIndex16)};
  }
  void Draw() { DrawTemplateTestAccess::Draw(context.GetRenderExecutor(), scheduler.Current(), Args()); }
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
  void Height(float depth) { shaders.SetGsUserSgpr(4, std::bit_cast<u32>(depth), HW::UserSgprType::Unknown); }
  void Word(float value) { shaders.SetPsUserSgpr(20, std::bit_cast<u32>(value), HW::UserSgprType::Unknown); }
  // A register was written: the engine's shortcuts look again. With `key`, the template's key sees it, too.
  void Wrote(bool key) {
    HW::g_context_register_writes++;
    if (key) {
      registers.NoteRawWrite(0, ++m_writes);
    }
  }
  // All registers have what they have, under this name: the template's key and the chains tell draws apart by it.
  void Key(uint32_t key) {
    registers.NoteRawWrite(0, key);
    Wrote(false);
  }
  // Which pixel shader: with a second buffer that it reads or writes; ManyWords: one that it reads, and so much user data
  // together with the vertex shader's that push words have no room for it.
  enum class Second { None, Reads, Writes, ManyWords, WritesFirst };
  void Pixel(Second second) {
    const auto many = static_cast<size_t>(second == Second::ManyWords);
    shaders.SetPsShaderBase(reinterpret_cast<uint64_t>(m_pixel[static_cast<size_t>(second)].data()));
    shaders.SetPsShaderResource2({.user_sgpr = static_cast<uint8_t>(many ? 32 : 21)});
    shaders.SetEsShaderBase(reinterpret_cast<uint64_t>(m_vertex[many].data()));
    shaders.SetGsShaderResource2({.user_sgpr = static_cast<uint8_t>(many ? 24 : 5)});
  }
  // A compute step that writes `value` into 64 words. Two such steps differ in a push word alone.
  void ComputeRegisters(float value, uint64_t address = Written) {
    static std::vector<u32> store;
    if (store.empty()) { // Writes s5 into the buffer of s0 to s3.
      store = {EncodeVop1(0x01, 1, 5), EncodeMubuf0(0x1c, 0, true, false), EncodeMubuf1(1, 0, 0)};
      AppendEnd(&store);
      ShaderMapUserData(reinterpret_cast<uint64_t>(store.data()),
                        {.type = Prospero::ShaderBinaryType::kCs, .code_size_bytes = static_cast<uint32_t>(store.size() * sizeof(u32))});
    }
    shaders.SetCsShader({.data_addr = reinterpret_cast<uint64_t>(store.data()), .num_thread_x = 64, .num_thread_y = 1,
                         .num_thread_z = 1, .wave_size = 64, .user_sgpr = 6, .tgid_x_en = true});
    const std::array<uint32_t, 6> words{static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32u) | (4u << 16u), 64,
                                        DstSel(4, 5, 6, 7) | (static_cast<u32>(Prospero::BufferFormat::k32Float) << 12u), 0,
                                        std::bit_cast<uint32_t>(value)};
    for (uint32_t i = 0; i < words.size(); i++) {
      shaders.SetCsUserSgpr(i, words[i], HW::UserSgprType::Unknown);
    }
  }
  void Compute(float value, uint64_t address = Written) {
    ComputeRegisters(value, address);
    Require(Name, "compute step", executor.DispatchDirect(0, scheduler.Current(), 1, 1, 1, 0x41u), "not made");
  }
  // Another picture: `side` + 1 texels wide and high, with this tile mode (0: linear); 32x32 of four floats is a target's.
  void AnyPicture(uint64_t address, uint32_t tile_mode, uint32_t side = 7, bool of_target = false) {
    const auto words = PictureWords(address, tile_mode, side, of_target);
    for (u32 i = 0; i < 8; i++) {
      shaders.SetPsUserSgpr(i, words[i], HW::UserSgprType::Unknown);
    }
  }
  static std::array<u32, 8> PictureWords(uint64_t address, uint32_t tile_mode, uint32_t side, bool of_target) {
    const auto format = of_target ? Prospero::BufferFormat::k32_32_32_32Float : Prospero::BufferFormat::k32Float;
    return {static_cast<u32>(address >> 8u), (static_cast<u32>(format) << 20u) | ((side & 3u) << 30u), (side >> 2u) | (side << 14u),
            DstSel(4, 4, 4, 4) | (tile_mode << 20u) | (static_cast<u32>(Prospero::ImageType::kColor2D) << 28u), 0, 0, 0, 0};
  }
  // One texel of the middle of the last normal draw's target.
  std::array<float, 4> Middle(VulkanHarness &vulkan, uint32_t target = 0) {
    const auto pixels = vulkan.ReadCachedTexel(Name, context, DrawTemplateTestAccess::Targets(executor)[target], {}, {Extent, Extent, 1});
    std::array<float, 4> texel{};
    std::memcpy(texel.data(), pixels.data() + 4u * (Extent / 2 * Extent + Extent / 2), sizeof(texel));
    return texel;
  }
  // Whether the depth targets have HTILE, and where the last one set and its HTILE are.
  bool htile = false;
  uint64_t depth_address = Base;
  static uint64_t HtileAddress(bool second) { return Base + (second ? 0xb8000 : 0xb0000); }
  // The depth target: the first one or a second.
  void DepthTarget(bool second) {
    HW::DepthRenderTarget depth{};
    depth.z_info.format = Prospero::DepthFormat::kZ32F;
    depth.stencil_info.format = Prospero::StencilFormat::k8UInt;
    depth.stencil_info.htile_stencil_disabled = true;
    if (htile) {
      depth.z_info.htile_acceleration = true;
      depth.z_info.texture_compatibility = Prospero::TextureCompatiblePlaneCompression::kEnable;
      depth.z_info.z_compare_base = Prospero::ZCompareBase::kZMax;
      depth.stencil_info.texture_compatibility = Prospero::TextureCompatibleStencil::kEnable;
      depth.stencil_info.htile_stencil_disabled = false;
      depth.htile_data_base_addr = HtileAddress(second);
    }
    depth_address = Base + (second ? 0x80000 : 0);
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
      if (i == static_cast<size_t>(Second::WritesFirst)) { // The buffer that it writes is its first one.
        code.insert(code.end(), {EncodeVop1(0x01, 2, 20), EncodeMubuf0(0x1c), EncodeMubuf1(2, 4, 30)});
      }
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
    registers.SetViewportScaleOffset(0, Extent / 2, Extent / 2, Extent / 2, Extent / 2, 0.5f, 0.5f);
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
  std::array<std::vector<u32>, 5> m_pixel;
  uint32_t m_writes = 0;
};

uint64_t LineNumber(const std::string &line, std::string_view name);
// Since the program began: every hit of a template was drawn or given up on purpose. To be asked while no draw is on its way.
int64_t HitsWithoutEnd(const std::string &line) {
  return static_cast<int64_t>(LineNumber(line, " of=") - LineNumber(line, " drawn=") - LineNumber(line, " given-up="));
}
void RequireHitsEnded(const char *name) {
  const auto line = DrawTemplateCounts::TheBook().TakeLine({});
  Require(name, "hits",
          line.find(" | drawn=") != std::string::npos && HitsWithoutEnd(line) == 0,
          "a hit was neither drawn nor given up: " + line);
}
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
    // One wrong thing. `diff` alone has to rise (or `also` with it), and the check called `what` has to be the one that saw it.
    const auto wrong = [&](Diff diff, const char *what, const std::function<void()> &make, const std::function<void()> &undo,
                           std::optional<Diff> also = {}) {
      make();
      auto seen = draw();
      undo();
      if (!seen.hit) {
        fail(what, seen, "no hit");
      }
      if (also) {
        seen.names.erase(DiffNames[*also]);
      }
      if (seen.differ == 0 || seen.names.size() != 1 || !seen.names.contains(DiffNames[diff]) ||
          (!also && seen.names.at(DiffNames[diff]) != seen.differ)) {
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
    const auto stored = [&](Diff diff, const char *what, const std::function<void(Payload &)> &make, std::optional<Diff> also = {}) {
      auto *const payload = DrawTemplateTestAccess::Last(executor);
      Require(name, what, payload != nullptr, "no template");
      const auto kept = std::make_unique<Payload>(*payload);
      wrong(diff, what, [&] { make(*payload); }, [&] { *payload = *kept; }, also);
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
    std::snprintf(memory, sizeof(memory), " | tables=1 MiB=%.1f mt=-\n",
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
      // (Nor do the chains of the normal way, which have the same hash: they are made to look at each value.)
      const auto look = [&] {
        scene.Wrote(false);
        scene.scheduler.Current().GetGraphicsState().dynamic_vs_program = nullptr;
        DrawTemplateTestAccess::ForgetTargets(executor);
      };
      wrong(diff, what, [&] { make(); look(); }, [&] { undo(); look(); });
    };
    const auto offset = registers.GetPolyOffset();
    const auto other_offset = [&](auto change) {
      unseen(DiffBias, "depth bias", [&] { auto next = offset; change(next); registers.SetPolyOffset(next); },
             [&] { registers.SetPolyOffset(offset); });
    };
    other_offset([](HW::PolyOffset &o) { o.front_offset = 4; });
    unseen(DiffState, "blend constants", [&] { registers.SetBlendColor({0.5f, 0, 0, 0}); }, [&] { registers.SetBlendColor({}); });
    unseen(DiffState, "viewport", [&] { registers.SetViewportScaleOffset(0, 8, 16, 16, 16, 0.5f, 0.5f); },
           [&] { registers.SetViewportScaleOffset(0, 16, 16, 16, 16, 0.5f, 0.5f); });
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
    // Each part of these comparisons alone.
    stored(DiffTarget, "rt-size", [](Payload &p) { p.render_state.height += 1; });
    stored(DiffTarget, "rt-count", [](Payload &p) { p.render_state.num_color_attachments += 1; });
    stored(DiffTarget, "rt-color-attachment", [](Payload &p) { p.render_state.color_attachments[3].image_layout = vk::ImageLayout::eGeneral; });
    stored(DiffTarget, "rt-depth-attachment", [](Payload &p) { p.render_state.depth_stencil_attachment.image_view = p.colors[0].view; });
    stored(DiffTarget, "rt-depth-attachment", [](Payload &p) { p.render_state.depth_stencil_attachment.image_layout = vk::ImageLayout::eGeneral; });
    stored(DiffTarget, "rt-depth-attachment", [](Payload &p) { p.render_state.depth_stencil_attachment.has_depth = !p.render_state.depth_stencil_attachment.has_depth; });
    stored(DiffTarget, "rt-depth-attachment", [](Payload &p) { p.render_state.depth_stencil_attachment.has_stencil = !p.render_state.depth_stencil_attachment.has_stencil; });
    stored(DiffTarget, "rt-depth-attachment", [](Payload &p) { p.render_state.depth_stencil_attachment.stencil_clear = !p.render_state.depth_stencil_attachment.stencil_clear; });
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

    // What a hit leaves for later draws.
    stored(DiffAfter, "depth clear value", [](Payload &p) { p.depth_info.depth_clear_value += 0.5f; });
    for (uint32_t i = 0; i < 4; i++) { // Another draw in front, then this one: the chain's marks are of the other one.
      scene.Key(9000 + i);
      registers.SetViewportScissor(0, 0, 0, 16, 16, false);
      const auto other = draw();
      registers.SetViewportScissor(0, 0, 0, 32, 32, false);
      if (other.hit || other.differ != 0) {
        fail("another draw in front", other, "it is new");
      }
      scene.Key(0);
      if (i == 0) {
        settle("behind another draw");
      } else {
        quiet("behind another draw");
      }
    }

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
      if (!table) { // The vertex shader's set, its hash fitting the bytes.
        stored(DiffDesc, "descriptor-bytes-set0", [](Payload &p) {
          p.set0_bytes[p.stages[0].buffers[0].db_offset + 8u] ^= 0x40u;
          p.set0_hash = DescriptorHeap::HashDescriptorBlock(p.pipeline->descriptor_set_layout, {p.set0_bytes.data(), p.set0_size});
        });
      }
      stored(DiffPush, "push word", [](Payload &p) { p.stages[1].buffers[0].buffer_offset ^= 4u; });
    }
    scene.Corners(DrawTemplateScene::Base + 0x34000);
    // --- Buffers that a hit keeps, although the game has written to them (by a switch for tests: the engine's own question
    // whether it may keep a buffer is answered with yes).
    scene.Pixel(Second::None);
    scene.Buffer(12, DrawTemplateScene::Large + 4, 0x3000);
    settle("a buffer to keep");
    const auto keep = [&](const char *what, uint64_t address, uint32_t records) {
      wrong(DiffBuf, what,
            [&] {
              scene.Buffer(12, address, records);
              scene.Write(address, 0.125f);
              g_draw_template_keeps_dirty = true;
            },
            [&] {
              g_draw_template_keeps_dirty = false;
              scene.Buffer(12, DrawTemplateScene::Large + 4, 0x3000);
            });
    };
    keep("pre-sync-kept-cpu-dirty", DrawTemplateScene::Large + 4, 0x3000); // the same descriptor
    keep("pre-sync-fast-cpu-dirty", DrawTemplateScene::Large + 0x204, 0x2000); // another one, in the same buffer
    // One that is looked up again (new bytes), but with another size than the template goes on with.
    wrong(DiffBuf, "resolved-buf-range",
          [&] {
            scene.Write(DrawTemplateScene::Large + 4, 0.125f);
            DrawTemplateTestAccess::Last(executor)->stages[1].buffers[0].info.range -= 16;
          },
          [&] { DrawTemplateTestAccess::Last(executor)->stages[1].buffers[0].info.range += 16; }, DiffDesc);
    { // A typed buffer that a hit keeps although a picture has come to lie on it since.
      static std::vector<u32> typed;
      typed.clear();
      AppendVMovLiteral(&typed, 20, 0x3f000000u);
      AppendVMovLiteral(&typed, 21, 0x3f000000u);
      AppendVMovU32(&typed, 30, 0);
      typed.insert(typed.end(), {EncodeMimg0(0x27, 1), EncodeMimg1(0, 20, 0, 2), EncodeMubuf0(0x00), EncodeMubuf1(1, 3, 30), EncodeVop1(0x01, 2, 20)});
      AppendVMovLiteral(&typed, 3, 0x3f800000u);
      typed.insert(typed.end(), {EncodeExp0(0x00, 0xf, false), EncodeExp1(0, 1, 2, 3), EncodeExp0(0x03, 0xf), EncodeExp1(0, 1, 2, 3)});
      AppendEnd(&typed);
      ShaderMapUserData(reinterpret_cast<uint64_t>(typed.data()),
                        {.type = Prospero::ShaderBinaryType::kPs, .code_size_bytes = static_cast<uint32_t>(typed.size() * sizeof(u32))});
      constexpr uint64_t place = DrawTemplateScene::Base + 0xc0000;
      scene.shaders.SetPsShaderBase(reinterpret_cast<uint64_t>(typed.data()));
      scene.Buffer(12, place, 0x3000);
      settle("a typed buffer");
      Require(name, "a typed buffer", (DrawTemplateTestAccess::Last(executor)->stages[1].buffers[0].flags & 0x0au) == 0x0au, "the template does not keep it");
      const auto kept = DrawTemplateTestAccess::Last(executor)->stages[1].buffers[0];
      scene.Key(7); // Another draw brings the picture.
      scene.Picture(place);
      (void)draw();
      scene.Picture(DrawTemplateScene::Texture);
      scene.Key(0);
      settle("a typed buffer on a picture");
      stored(DiffBuf, "pre-sync-kept-texel-img",
             [&](Payload &p) { // As it was without the picture, but for the number that says so.
               p.stages[1].buffers[0] = kept;
               p.stages[1].buffers[0].image_set = DrawTemplateTestAccess::ImageSet(scene.context.GetTextureCache());
             });
    }
    scene.Pixel(Second::None);
    scene.Buffer(12, DrawTemplateScene::Constants, 16);
    // --- What a hit writes down for the draws behind it.
    settle("behind another draw");
    const auto leaves = [&](const char *what, void (*how)(CommandBuffer::GraphicsState &, const CommandBuffer::GraphicsState &)) {
      wrong(DiffAfter, what,
            [&] { // A normal draw with another viewport is in front.
              registers.SetViewportScaleOffset(0, 8, 16, 16, 16, 0.5f, 0.5f);
              scene.Key(8);
              (void)draw();
              registers.SetViewportScaleOffset(0, 16, 16, 16, 16, 0.5f, 0.5f);
              scene.Key(0);
              g_draw_template_leaves_wrong = how;
            },
            [&] { g_draw_template_leaves_wrong = nullptr; });
    };
    leaves("dynamic state chain", [](auto &left, const auto &before) { // The chain goes on as if the hit had not been there.
      left.dynamic_vs_program = before.dynamic_vs_program;
      left.dynamic_cx_hash = before.dynamic_cx_hash;
    });
    leaves("marks of the dynamic state", [](auto &left, const auto &before) { left.viewports = before.viewports; });
    leaves("marks of the dynamic state", [](auto &left, const auto &) { left.color_write_count = 0; });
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
    // The line says of each kind what its first difference was, as the line of that one did.
    std::map<std::string, std::string> firsts;
    for (const auto &text : log.End()) {
      const auto kind = text.find(": "), what = text.find(": ", kind + 2), end = text.find(" (tmpl=");
      if (text.starts_with("draw-template verify-diff #") && what != text.npos && end != text.npos) {
        auto name_of_it = text.substr(what + 2, end - what - 2);
        std::ranges::replace(name_of_it, ' ', '-');
        firsts.try_emplace(text.substr(kind + 2, what - kind - 2), name_of_it);
      }
    }
    Require(name, "kinds", firsts.size() == DiffCount, std::to_string(firsts.size()) + " kinds of differences");
    for (const auto &[kind, what] : firsts) {
      const auto field = " " + kind + "=";
      const auto part = last.substr(last.find(" | diff:"));
      Require(name, "name of a difference", part.find(field + std::to_string(LineNumber(part, field)) + "(" + what + ")") != std::string::npos,
              kind + ": " + what + " is not in " + last);
    }
    std::printf("%s", last.c_str());
  }
  // The scene is gone, and its table with it. What it counted is not.
  const auto after = TheBook().TakeLine({});
  Require(name, "end", after.find(" entries=0 ") != std::string::npos && after.ends_with(" | tables=0 MiB=0.0 mt=-\n") &&
                           LineNumber(after, "verify-diff=") != 0,
          after);
  while (CardMemory::GiveBackKept(graphics->allocator, {GiveBack::Most, 0}, UINT64_MAX).entries != 0) {
  }
  graphics->DestroyAllocator();
  std::printf("[gpu]     %-32s ok (%llu differences found, %llu hits)\n", name, static_cast<unsigned long long>(compared),
              static_cast<unsigned long long>(hits));
}

namespace {

// One draw that a template makes stands between two normal draws of another kind. The second of them has to come out as if no
// draw had a template: whatever a hit changes on the command buffer or in the caches must not be mistaken for the first one's.
void CheckDrawsAfterHit(VulkanHarness &vulkan, DrawTemplateScene &scene) {
  constexpr const char *name = "DrawTemplateNext";
  constexpr uint32_t Side = DrawTemplateScene::Extent;
  auto &book = DrawTemplateCounts::TheBook();
  auto &registers = scene.registers;
  using Second = DrawTemplateScene::Second;
  struct Case {
    const char *name;
    std::function<void()> other; // what the normal draws have and the template's draw has not
    std::function<void()> back;
    uint32_t key = 10000; // of the draw in the middle
  };
  const auto offset = registers.GetPolyOffset();
  const auto first_stencil = registers.GetStencilControl();
  const auto first_masks = registers.GetStencilMask();
  // Each draw in the middle adds 1 to the stencil, so what the next one does to it shows.
  constexpr auto add = static_cast<uint8_t>(Prospero::StencilOp::kAddWrap), invert = static_cast<uint8_t>(Prospero::StencilOp::kInvert);
  const HW::StencilControl stencil{add, add, add, add, add, add};
  auto masks = first_masks;
  masks.stencil_writemask = masks.stencil_writemask_bf = 0xff;
  registers.SetStencilControl(stencil);
  registers.SetStencilMask(masks);
  const std::vector<Case> cases{
      {"nothing but the user data", [] {}, [] {}},
      {"viewport", [&] { registers.SetViewportScaleOffset(0, 8, 8, 8, 8, 0.5f, 0.5f); },
       [&] { registers.SetViewportScaleOffset(0, 16, 16, 16, 16, 0.5f, 0.5f); }},
      {"scissor", [&] { registers.SetViewportScissor(0, 0, 0, 16, 16, false); },
       [&] { registers.SetViewportScissor(0, 0, 0, Side, Side, false); }},
      {"blend constants", [&] { registers.SetBlendColor({0.25f, 0.5f, 0.75f, 1}); }, [&] { registers.SetBlendColor({1, 1, 1, 1}); }},
      {"depth offset", [&] { auto o = offset; o.front_offset = o.back_offset = 4096; registers.SetPolyOffset(o); },
       [&] { registers.SetPolyOffset(offset); }},
      {"stencil operation", [&] { registers.SetStencilControl({invert, invert, invert, invert, invert, invert}); }, [&] { registers.SetStencilControl(stencil); }},
      {"stencil masks", [&] { auto m = masks; m.stencil_writemask = m.stencil_writemask_bf = 0xf0; registers.SetStencilMask(m); },
       [&] { registers.SetStencilMask(masks); }},
      {"depth not written",
       [&] { auto c = registers.GetDepthControl(); c.z_write_enable = false; registers.SetDepthControl(c); },
       [&] { auto c = registers.GetDepthControl(); c.z_write_enable = true; registers.SetDepthControl(c); }},
      {"no stencil", [&] { scene.Depth(false); }, [&] { scene.Depth(true); }},
      {"one target less", [&] { registers.SetRenderTargetMask(0xf); }, [&] { registers.SetRenderTargetMask(0xf00f); }},
      {"one target more", [&] { registers.SetRenderTargetMask(0xf00f); }, [&] { registers.SetRenderTargetMask(0xf); }, 10001},
      {"another target", [&] { registers.SetColorBase(0, {.addr = DrawTemplateScene::OtherTarget}); },
       [&] { registers.SetColorBase(0, {.addr = DrawTemplateScene::Base + 0x10000}); }},
      {"another depth target", [&] { scene.DepthTarget(true); }, [&] { scene.DepthTarget(false); }},
      {"depth clear value", [&] { registers.SetDepthClearValue(0.75f); }, [&] { registers.SetDepthClearValue(0); }},
      {"pipeline", [&] { scene.Pixel(Second::Reads); scene.Buffer(16, DrawTemplateScene::Constants, 16); },
       [&] { scene.Pixel(Second::None); }},
      {"a shader that writes", [&] { scene.Pixel(Second::Writes); scene.Buffer(16, DrawTemplateScene::Written, 16); },
       [&] { scene.Pixel(Second::None); }},
      {"index buffer", [&] { scene.indices = DrawTemplateScene::OtherIndices; },
       [&] { scene.indices = DrawTemplateScene::Base + 0x30000; }},
      {"corners", [&] { scene.Corners(DrawTemplateScene::SmallCorners); }, [&] { scene.Corners(DrawTemplateScene::Base + 0x34000); }},
      {"picture", [&] { scene.Picture(DrawTemplateScene::OtherTexture); }, [&] { scene.Picture(DrawTemplateScene::Texture); }},
      {"buffer", [&] { scene.Buffer(12, DrawTemplateScene::Constants + 8, 4); },
       [&] { scene.Buffer(12, DrawTemplateScene::Large + 4, 0x3000); }},
      {"user data in the small table", [&] { scene.Pixel(Second::ManyWords); scene.Buffer(16, DrawTemplateScene::Constants, 16); },
       [&] { scene.Pixel(Second::None); }},
  };
  // Blending with the constants: they show in the picture.
  for (const auto slot : {0u, 3u}) {
    registers.SetBlendControl(slot, {.color_srcblend = static_cast<uint8_t>(Prospero::BlendFactor::kConstantColor),
                                     .alpha_srcblend = static_cast<uint8_t>(Prospero::BlendFactor::kConstantColor),
                                     .enable = true});
  }
  registers.SetBlendColor({1, 1, 1, 1});
  uint32_t key = 20000;
  const auto draw = [&](uint32_t as, float word, std::optional<bool> hit, bool templates, const Case &c, const char *step) {
    if (!templates) {
      DrawTemplateTestAccess::Forget(scene.executor);
    }
    scene.Key(as);
    scene.Word(word);
    scene.Height(0.1f + word / 20.0f);
    scene.Draw();
    const auto line = book.TakeLine({});
    Require(name, c.name, !hit.has_value() || (line.find(" hits=1/1 ") != std::string::npos) == (*hit && templates),
            std::string(step) + ": " + line);
  };
  for (const auto &c : cases) {
    c.back();
    // The draw in the middle, until its template hits; and the picture that all start from.
    for (uint32_t i = 0; i < 3; i++) {
      scene.Frame();
      draw(c.key, 9, i == 2 ? std::optional(true) : std::nullopt, true, c, "the draw in the middle");
    }
    const auto run = [&](bool templates) {
      std::vector<u32> seen;
      scene.Frame();
      for (const bool others : {true, false}) { // Every run begins with a stencil of 0, in the other depth picture, too.
        if (others) {
          c.other();
        }
        constexpr auto zero = static_cast<uint8_t>(Prospero::StencilOp::kZero);
        registers.SetStencilControl({zero, zero, zero, zero, zero, zero});
        registers.SetStencilMask(masks);
        draw(++key, 8, false, templates, c, "stencil 0");
        registers.SetStencilControl(stencil);
        c.back();
      }
      const uint32_t other = ++key;
      draw(c.key, 9, true, templates, c, "the picture before");
      c.other();
      draw(other, 2, false, templates, c, "the first normal draw");
      auto targets = DrawTemplateTestAccess::Targets(scene.executor);
      c.back();
      draw(c.key, 1, true, templates, c, "the template's draw");
      auto &cache = scene.context.GetTextureCache();
      seen.push_back(std::bit_cast<u32>(cache.GetImage(targets[2]).htile_clear_value));
      c.other();
      draw(other, 3, false, templates, c, "the second normal draw");
      targets = DrawTemplateTestAccess::Targets(scene.executor);
      c.back();
      const auto plane = [&](ImageId id, bool with_stencil) {
        const auto add = [&](bool aspect) {
          const auto pixels = vulkan.ReadCachedTexel(name, scene.context, id, {}, {Side, Side, 1}, 0, 0, aspect);
          seen.insert(seen.end(), pixels.begin(), pixels.end());
        };
        add(false);
        if (with_stencil) {
          add(true);
        }
      };
      plane(targets[0], false);
      plane(targets[1], false);
      plane(targets[2], true);
      // The targets of the draw in the middle, where they are others.
      draw(++key, 4, false, templates, c, "the usual targets"); // (It covers them: only what lies beside it is looked at.)
      return seen;
    };
    const auto wanted = run(false);
    for (uint32_t i = 0; i < 3; i++) { // (Two more frames, and the draw in the middle has its template again.)
      scene.Frame();
      draw(c.key, 9, i == 2 ? std::optional(true) : std::nullopt, true, c, "the draw in the middle again");
    }
    const auto seen = run(true);
    Require(name, c.name, wanted.size() == seen.size(), "sizes");
    for (size_t i = 0; i < seen.size(); i++) {
      Require(name, c.name, seen[i] == wanted[i],
              (i == 0 ? std::string("the clear value on the depth picture")
                      : "value " + std::to_string((i - 1) % (Side * Side * 4)) + " of plane " + std::to_string((i - 1) / (Side * Side * 4))) +
                  " after a hit: " + std::to_string(seen[i]) + " in place of " + std::to_string(wanted[i]));
    }
  }
  for (const auto slot : {0u, 3u}) {
    registers.SetBlendControl(slot, {});
  }
  registers.SetBlendColor({});
  registers.SetStencilControl(first_stencil);
  registers.SetStencilMask(first_masks);
  registers.SetRenderTargetMask(0xf00f);
  scene.Height(0.5f);
  scene.Key(0);
  std::printf("[gpu]     %-32s ok (%zu kinds of draws)\n", name, cases.size());
}

} // namespace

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

    // A hit that writes a buffer and then, for the next one, needs a new buffer that takes the first one in.
    constexpr uint64_t joined = DrawTemplateScene::Base + 0xc0000, inside = joined + 0x10000;
    scene.Pixel(DrawTemplateScene::Second::WritesFirst);
    scene.Buffer(12, DrawTemplateScene::Constants, 4);
    scene.Buffer(16, inside, 16);
    for (uint32_t i = 0; i < 3; i++) {
      scene.Frame();
      scene.Word(20.0f + static_cast<float>(i));
      draw(i == 2, "a shader that writes first");
    }
    scene.Buffer(12, joined, 0x8000);
    scene.Word(30.0f);
    const auto set = scene.context.GetBufferCache().BufferSetGeneration();
    draw(true, "buffers joined in the middle of a hit");
    Require(name, "joined buffers", scene.context.GetBufferCache().BufferSetGeneration() != set, "no buffer was joined");
    picture("buffers joined in the middle of a hit", 0.0f, 30.0f);
    scene.Pixel(DrawTemplateScene::Second::None); // Green is what that draw wrote.
    scene.Buffer(12, inside, 4);
    for (uint32_t i = 0; i < 3; i++) {
      scene.Frame();
      scene.Draw();
    }
    (void)book.TakeLine({});
    picture("what was written into the joined buffer", 30.0f, 30.0f);
    scene.Buffer(12, DrawTemplateScene::Large + 4, 0x3000);

    // A hit whose upload finds the ring full of this submission's own data: the engine submits in the middle of the draw and
    // goes on with a new command buffer.
    scene.Pixel(DrawTemplateScene::Second::ManyWords);
    scene.Buffer(16, DrawTemplateScene::Constants, 16);
    for (uint32_t i = 0; i < 3; i++) {
      scene.Frame();
      draw(i == 2, "user data in a small table");
    }
    Require(name, "small table", DrawTemplateTestAccess::Last(scene.executor)->stages[0].has_shader_data != 0,
            "the user data goes another way than this test wants");
    scene.scheduler.Finish();
    draw(true, "before the ring is full");
    auto &stream = scene.context.GetBufferCache().GetUtilityBuffer(MemoryUsage::Stream);
    const auto tick = scene.scheduler.CurrentTick();
    for (uint64_t bytes = 1u << 20u; bytes != 0; bytes /= 2) {
      while (stream.Map(bytes, 256, false).first != nullptr) {
        stream.Commit();
      }
    }
    Require(name, "full ring", scene.scheduler.CurrentTick() == tick, "submitted too early");
    scene.Word(7.0f);
    draw(true, "submitted in the middle of a hit");
    Require(name, "full ring", scene.scheduler.CurrentTick() != tick, "nothing was submitted in the hit");
    picture("submitted in the middle of a hit", 119.0f, 7.5f);
    scene.Pixel(DrawTemplateScene::Second::None);

    CheckDrawsAfterHit(vulkan, scene);
  }
  while (CardMemory::GiveBackKept(graphics->allocator, {GiveBack::Most, 0}, UINT64_MAX).entries != 0) {
  }
  graphics->DestroyAllocator();
  std::printf("[gpu]     %-32s ok\n", name);
}

// The engine's own DrawForker around the tail of a lane: the draw that a worker left writes memory, and a draw behind the tail reads
// it in the same pass, as a buffer of its pixel shader or as corners. It has to find the barrier of the write in front of it.
// (--fork-tail-only; with --fork-tail-off-only KYTY_FORK_TAIL_FIX=0, and the barrier is missing, as it was.)
void CheckForkTail(VulkanHarness &vulkan, bool off) {
  constexpr const char *name = "ForkTail";
  using Scene = DrawTemplateScene;
  using Access = DrawTemplateTestAccess;
  auto graphics = std::make_unique<GraphicContext>();
  vulkan.OwnContext(*graphics);
  uint32_t barriers = 0, missing = 0;
  {
    DrawTemplateScene scene(*graphics, true);
    CommandProcessor processor(scene.context, 0);
    DrawForker forker(scene.context, 0);
    auto &own = scene.executor;
    auto &lane = scene.context.GetForkExecutor(0);
    // The second corner of a triangle: the shader makes 3 of the 1, and it covers the whole target.
    constexpr uint64_t Corners = Scene::Written + 0x1000, Corner = Corners + 16;
    std::memcpy(reinterpret_cast<void *>(Corners), reinterpret_cast<const void *>(Scene::Base + 0x34000), 48);
    *reinterpret_cast<float *>(Corner) = 1.0f;
    const auto waits = [&] { return scene.scheduler.Current().HasPendingShaderWrites(); };
    enum Who { Alone, Tail, TailWithoutReader };
    for (uint32_t round = 0; round < 6; round++) {
      for (const bool corners : {false, true}) {
        for (const auto who : {Alone, Tail, TailWithoutReader}) {
          const uint64_t address = corners ? Corner : Scene::Written;
          const float value = corners ? 3.0f : static_cast<float>(10 + round);
          scene.Frame();
          scene.Corners(Scene::Base + 0x34000);
          scene.Pixel(Scene::Second::None);
          scene.Word(0.75f);
          scene.Wrote(true);
          scene.scheduler.EndRendering();
          scene.Draw();
          scene.Draw(); // opens the pass
          Require(name, "pass", !waits() && scene.scheduler.Current().IsRendering(), "a write waits already");
          const auto write = [&] {
            scene.Pixel(Scene::Second::Writes);
            scene.Buffer(16, address, 1);
            scene.Word(value);
            scene.Wrote(true);
            scene.Draw();
          };
          if (who == Alone) {
            write();
          } else { // MaybeFork's hand-over, and the draw that the worker left, on its lane.
            Access::BeginLane(lane, own);
            forker.BeginLaneTail(processor);
            Require(name, "lane", &scene.context.GetRenderExecutor() == &lane, "the tail does not run on the lane");
            write();
            Require(name, "lane", Access::Pending(lane, address) == 1, "the lane does not know what it wrote");
            forker.EndLaneTail(processor);
          }
          Require(name, "own", &scene.context.GetRenderExecutor() == &own, "still on the lane");
          Require(name, "write", waits() && scene.scheduler.Current().IsRendering(), "the write's barrier does not wait");
          const bool known = Access::Pending(own, address) == 1;
          Require(name, "list", known == (who == Alone || !off), known ? "the write is known" : "the write of the tail is lost");
          // The next hand-over gives a worker what this thread knows.
          auto &next = scene.context.GetForkExecutor(1);
          Access::BeginLane(next, own);
          Require(name, "next worker", (Access::Pending(next, address) == 1) == known, "a worker knows something else");
          if (who == TailWithoutReader) {
            scene.Pixel(Scene::Second::None);
            scene.Wrote(true);
            scene.Draw();
            // (A template that stands ends the pass for any write that waits.)
            Require(name, "no reader", waits() || KYTY_GETENV("KYTY_DRAW_TEMPLATE")[0] == '1', "a barrier for a draw that does not read");
            continue;
          }
          scene.Pixel(corners ? Scene::Second::None : Scene::Second::Reads);
          if (corners) {
            scene.Corners(Corners);
          } else {
            scene.Buffer(16, address, 1);
          }
          scene.Word(0.75f);
          scene.Wrote(true);
          scene.Draw();
          (waits() ? missing : barriers)++;
          Require(name, "barrier", waits() == (off && who == Tail),
                  std::string(waits() ? "no barrier" : "a barrier") + " between the write and the draw that reads it" +
                      (corners ? " as corners" : " in its pixel shader") + (who == Tail ? ", behind a lane's tail" : ""));
          if (!waits()) { // (Else the card may read too early.)
            const auto targets = Access::Targets(own);
            const auto pixels = vulkan.ReadCachedTexel(name, scene.context, targets[0], {}, {Scene::Extent, Scene::Extent, 1});
            for (size_t i = 0; i < pixels.size(); i += 4) {
              const float blue = corners ? 0.75f : 0.75f + value;
              Require(name, "picture", std::bit_cast<float>(pixels[i + 2]) == blue,
                      "pixel " + std::to_string(i / 4) + ": " + std::to_string(std::bit_cast<float>(pixels[i + 2])) + " in place of " + std::to_string(blue));
            }
          }
        }
      }
    }
  }
  while (CardMemory::GiveBackKept(graphics->allocator, {GiveBack::Most, 0}, UINT64_MAX).entries != 0) {
  }
  graphics->DestroyAllocator();
  std::printf("[gpu]     %-32s ok (%u barriers, %u missing)\n", off ? "ForkTailOff" : name, barriers, missing);
}

// Multi-thread rendering (KYTY_FORK_DRAWS=3) as DrawForker does it, around the engine's own draws: Thread_Gpu draws with its
// templates while workers record the end of the run on their lanes, their commands go behind its own, it goes on with the
// last lane's executor (the lane's tail), then with its own again. Each part has a picture, a buffer and user data of its own,
// so a draw that gets another part's descriptors shows. To be run with the thread checker as well. (--draw-template-fork-only)
namespace {

struct ForkTestWorker {
  ForkLane lane;
  HW::Context registers{};
  HW::UserConfig user_config{};
  HW::Shader shaders{};
  SpeculatedDraw draw;
  uint64_t cx_writes = 1;
  uint32_t draws = 0; // how many it is to do, and
  uint32_t done = 0;  // how many it did
  float word = 0;     // of its first draw; each one has 1 more
  const char *why = nullptr;
  uint64_t from = 0, to = 0, noted_from = 0, noted_to = 0;
  std::thread thread;

  void Run(DrawTemplateScene &scene) { // As DrawForker::RunJob, without the packets.
    auto &executor = scene.context.GetForkExecutor(lane.index);
    auto &capture = scene.scheduler.ForkCapture(lane.index);
    ShaderRecompiler::IR::t_resource_scratch_slot = ShaderRecompiler::IR::ResourcePlan::ScratchSlots - 1u - lane.index;
    LastWork::Attach(1u + lane.index);
    t_fork = &lane;
    t_fork_executor = &executor;
    t_image_lane = lane.index + 1u;
    HW::g_context_register_writes = ++cx_writes;
    lane.bail = why = nullptr;
    done = 0;
    DrawTemplateTestAccess::BeginJob(executor);
    capture.Begin(static_cast<VkCommandBuffer>(scene.scheduler.Current().Handle()));
    from = capture.Mark();
    noted_from = noted_to = LastWork::Position();
    while (done < draws) {
      const auto mark = capture.Mark();
      const auto counted = lane.draw_counts.Here();
      shaders.SetPsUserSgpr(20, std::bit_cast<u32>(word + static_cast<float>(done)), HW::UserSgprType::Unknown);
      draw.backing_writes = LibKernel::Memory::BackingWriteGeneration();
      draw.read_epoch = scene.context.CurrentBdaEpoch();
      draw.read_after = 0;
      if (!scene.context.GetPipelineCache().SpeculateGraphicsPrograms(registers, shaders, user_config,
                                                                      scene.context.GetBufferCache(), draw)) {
        why = "program not ready";
        break;
      }
      draw.reads_current = draw.global_reads_current = true;
      t_speculated_draw = &draw;
      try {
        DrawTemplateTestAccess::Draw(executor, scene.scheduler.Current(), scene.Args());
      } catch (const ForkBailSignal &) {
        DrawTemplateTestAccess::Abort(executor);
      }
      t_speculated_draw = nullptr;
      if (lane.bail != nullptr) {
        capture.Rollback(mark);
        lane.draw_counts.Rollback(counted);
        why = std::exchange(lane.bail, nullptr);
        break;
      }
      done++;
      noted_to = LastWork::Position();
    }
    to = capture.Mark();
    capture.End();
    cx_writes = HW::g_context_register_writes + 1u;
    t_fork = nullptr;
    t_fork_executor = nullptr;
    t_image_lane = 0;
  }
};

// What Thread_Gpu announces while workers run (ForkNote): they stop, and what they did does not count.
std::array<ForkTestWorker, ForkLanes> *g_fork_test_workers = nullptr;
const char *g_fork_test_quiesced = nullptr;
void ForkTestQuiesce(const char *why) {
  if (g_fork_test_quiesced == nullptr) {
    g_fork_test_quiesced = why;
    g_fork_stop.store(true, std::memory_order_release);
    for (auto &worker : *g_fork_test_workers) {
      if (worker.thread.joinable()) {
        worker.thread.join();
      }
    }
  }
}

} // namespace

void CheckDrawTemplateFork(VulkanHarness &vulkan) {
  constexpr const char *name = "DrawTemplateFork";
  using Scene = DrawTemplateScene;
  auto graphics = std::make_unique<GraphicContext>();
  vulkan.OwnContext(*graphics);
  {
    DrawTemplateScene scene(*graphics, true);
    auto &book = DrawTemplateCounts::TheBook();
    auto &scheduler = scene.scheduler;
    auto &context = scene.context;
    std::array<ForkTestWorker, ForkLanes> workers;
    g_fork_test_workers = &workers;
    for (uint32_t i = 0; i < ForkLanes; i++) {
      workers[i].lane.index = i;
    }
    uint64_t asked = 0, kept = 0, hits = 0, worker_hits = 0, windows = 0;
    uint64_t in_frame = 0, frames = 0; // Draws of workers in a frame that is taken apart (frameCensus.h), and such frames.
    std::map<std::string, uint32_t> quiesced;
    // What a part draws: a picture, a place in the constants, the user data of its first draw.
    struct Part {
      uint64_t picture;
      uint32_t constant;
      float word;
    };
    std::function<void()> also; // set behind a part's own things
    const auto set = [&](const Part &part, float more) {
      scene.Picture(part.picture);
      scene.Buffer(12, Scene::Constants + part.constant * 4u, 4);
      scene.Word(part.word + more);
      if (also) {
        also();
      }
    };
    const auto colors = [&](const char *step, float red, float green, float blue) {
      const auto targets = DrawTemplateTestAccess::Last(scene.executor)->colors;
      for (uint32_t target = 0; target < 2; target++) {
        const auto pixels =
            vulkan.ReadCachedTexel(name, context, targets[target].image_id, {}, {Scene::Extent, Scene::Extent, 1});
        const std::array<float, 4> wanted{red, green, blue, 1.0f};
        for (size_t i = 0; i < pixels.size(); i++) {
          Require(name, step, std::bit_cast<float>(pixels[i]) == wanted[i % 4],
                  "window " + std::to_string(windows) + ", target " + std::to_string(target) + ", value " + std::to_string(i) + ": " +
                      std::to_string(std::bit_cast<float>(pixels[i])) + " in place of " + std::to_string(wanted[i % 4]));
        }
      }
    };
    const auto picture = [&](const char *step, const Part &part, float more) {
      colors(step, part.picture == Scene::Texture ? 0.25f : 0.625f, 0.5f + static_cast<float>(part.constant), part.word + more);
    };
    const auto draw = [&](const Part &part, uint32_t count) {
      for (uint32_t i = 0; i < count; i++) {
        set(part, static_cast<float>(i));
        scene.Draw();
      }
    };
    // One run. Returns the picture that has to be there now.
    const auto window = [&](uint32_t count, const Part &own, uint32_t own_draws, std::span<const Part> theirs, uint32_t their_draws) {
      windows++;
      EXIT_IF(!scheduler.ForkPossible() || !scheduler.Current().IsRendering());
      scheduler.PopPendingOperations(false);
      for (uint32_t i = 0; i < count; i++) {
        auto &worker = workers[i];
        set(theirs[i], 0);
        worker.registers = scene.registers;
        worker.user_config = scene.user_config;
        worker.shaders = scene.shaders;
        worker.word = theirs[i].word;
        worker.draws = their_draws;
        (void)scheduler.PrepareForkCommand(i, worker.registers, worker.user_config, worker.shaders);
        DrawTemplateTestAccess::BeginLane(context.GetForkExecutor(i), scene.executor);
      }
      g_fork_stop.store(false, std::memory_order_release);
      g_fork_test_quiesced = nullptr;
      context.GetMutex().Lock();
      for (uint32_t i = 0; i < count; i++) {
        workers[i].thread = std::thread([&scene, &worker = workers[i]] { worker.Run(scene); });
      }
      t_fork_quiesce = &ForkTestQuiesce;
      draw(own, own_draws);
      t_fork_quiesce = nullptr;
      for (uint32_t i = 0; i < count; i++) {
        if (workers[i].thread.joinable()) {
          workers[i].thread.join();
        }
        asked += workers[i].done + (workers[i].why != nullptr ? 1u : 0u);
      }
      context.GetMutex().Unlock();
      if (g_fork_test_quiesced != nullptr) { // DrawForker::DropFork: this thread does it all.
        quiesced[g_fork_test_quiesced]++;
        for (uint32_t i = 0; i < count; i++) {
          scheduler.ForkCapture(i).Rollback(workers[i].from);
          DrawTemplateTestAccess::ForgetJob(context.GetForkExecutor(i));
          workers[i].lane.touched_buffers.clear();
          workers[i].lane.touched_images.clear();
          workers[i].lane.draw_counts.Clear();
        }
        for (uint32_t i = 0; i < count; i++) {
          draw(theirs[i], their_draws);
        }
        return count - 1u;
      }
      uint32_t last = 0;
      for (uint32_t i = 0; i < count; i++) { // DrawForker::Finish
        auto &worker = workers[i];
        if (i > 0 && workers[i - 1].done < workers[i - 1].draws) {
          scheduler.ForkCapture(i).Rollback(worker.from);
          DrawTemplateTestAccess::ForgetJob(context.GetForkExecutor(i));
          worker.lane.draw_counts.Clear();
          continue;
        }
        last = i;
        scheduler.SpliceFork(i, worker.from, worker.to);
        LastWork::Splice(i, worker.noted_from, worker.noted_to);
        context.GetBufferCache().ApplyForkTouches(worker.lane.touched_buffers);
        context.GetTextureCache().MarkImagesAccessed(worker.lane.touched_images);
        worker.lane.touched_buffers.clear();
        worker.lane.touched_images.clear();
        Require(name, "counted", worker.lane.draw_counts.Draws() == worker.done, "a worker's draws by its own count");
        if (FrameCensus::Taking()) { // CountKeptDraws
          FrameCensus::g_census.Now().Append(worker.lane.draw_counts.Frame());
          in_frame += worker.done;
        }
        worker.lane.draw_counts.Clear();
        kept += worker.done;
      }
      HW::g_context_register_writes++;
      return last;
    };
    const auto tail = [&](uint32_t lane, const auto &draws) { // DrawForker::BeginLaneTail, EndLaneTail
      t_fork_executor = &context.GetForkExecutor(lane);
      t_image_lane = lane + 1u;
      const auto writes = HW::g_context_register_writes;
      HW::g_context_register_writes = ++workers[lane].cx_writes;
      draws();
      workers[lane].cx_writes = HW::g_context_register_writes + 1u;
      HW::g_context_register_writes = writes + 1u;
      DrawTemplateTestAccess::EndLane(scene.executor, context.GetForkExecutor(lane));
      t_fork_executor = nullptr;
      t_image_lane = 0;
    };

    const Part mine{Scene::Texture, 1, 10}, mine_again{Scene::Texture, 2, 40};
    const std::array<Part, 2> theirs{Part{Scene::OtherTexture, 3, 100}, Part{Scene::Texture, 5, 200}};
    const Part rest{Scene::OtherTexture, 6, 300};
    for (const auto &part : {mine, theirs[0]}) { // templates on Thread_Gpu for both pictures
      for (uint32_t i = 0; i < 3; i++) {
        scene.Frame();
        draw(part, 2);
      }
    }
    picture("before", theirs[0], 1);

    std::string line = book.TakeLine({});
    Require(name, "line", line.ends_with(" mt=-\n"), "no worker has asked yet: " + line);
    const uint32_t rounds = 60;
    const auto flip = [] { FrameCensus::g_census.Flip(Common::DebugCounters::Get(Common::DebugCounters::Counter::Draws), 0); };
    for (uint32_t round = 0; round < rounds; round++) {
      scene.Frame();
      const bool taken = round % 5u < 2; // With one worker and with two.
      if (taken) {
        Require(name, "frame", FrameCensus::g_census.Want(0), "the last one was not read");
        FrameCensus::g_census.TakeAny();
        in_frame = 0;
        flip();
      }
      draw(mine, 2); // opens the pass
      const uint32_t count = 1u + round % 2u;
      const auto last = window(count, mine, 12, theirs, 8);
      if (round % 3u == 0) {
        picture("the workers' draws", theirs[count - 1u], 7);
        draw(mine, 1);
      }
      tail(last, [&] { draw(rest, 3); });
      if (round % 3u == 1) {
        picture("the lane's tail", rest, 2);
      }
      draw(mine_again, 1); // The same descriptors as before the workers, from this thread's own ring again.
      picture("this thread's own draw behind a lane's tail", mine_again, 0);
      if (round % 7u == 6) {
        scheduler.Finish();
      }
      if (taken) {
        flip();
        Require(name, "frame", FrameCensus::g_census.Take([&](const FrameCensus::Frame &frame) {
          const auto &all = frame.list.Draws();
          Require(name, "frame", all.size() == frame.all_draws + in_frame && in_frame == 8u * count && frame.lost == 0,
                  std::to_string(all.size()) + " draws in its list, " + std::to_string(frame.all_draws) + " of this thread and " + std::to_string(in_frame) + " of workers");
          for (const auto &one : all) { // A worker's draw is what this thread's is: the scene has one pair of shaders and one set of targets.
            Require(name, "frame", one.vertex == all[0].vertex && one.pixel == all[0].pixel && one.pipeline == all[0].pipeline && one.depth == all[0].depth && one.index == all[0].index &&
                                       std::ranges::equal(frame.list.Colors(one), frame.list.Colors(all[0])) && one.colors == 2 && one.tested && one.indices == 3 && one.instances == 1 &&
                                       one.width == Scene::Extent && one.height == Scene::Extent && one.view_x == 0 && one.view_y == 0 && one.view_width == Scene::Extent &&
                                       one.view_height == Scene::Extent && one.vertex != 0 && one.pixel != 0 && one.pipeline != 0 && one.depth != 0,
                    "draw " + std::to_string(&one - all.data()) + " of " + std::to_string(all.size()) + " is another one");
          }
          frames++;
        }), "it did not end");
      }
      line = book.TakeLine({});
      hits += LineNumber(line, "hits=");
      Require(name, "check mode", line.find(" verify-diff=0/") != std::string::npos, line); // (Off, or no difference.)
      const auto got = LineNumber(line, " mt=worker-hits:");
      worker_hits += got;
      Require(name, "line", line.ends_with(" mt=worker-hits:" + std::to_string(got) + "/" + std::to_string(asked) + "\n"),
              line + " draws that workers asked for: " + std::to_string(asked));
      asked = 0;
    }
    for (uint32_t i = 0; i < 2; i++) {
      Require(name, "tables", DrawTemplateTestAccess::Tables(context.GetForkExecutor(i)) == 1,
              "the tail of lane " + std::to_string(i) + " has no templates of its own: " + line + ", worker 1: " +
                  std::to_string(workers[1].done) + (workers[1].why != nullptr ? workers[1].why : "") + ", worker 0: " +
                  std::to_string(workers[0].done) + (workers[0].why != nullptr ? workers[0].why : ""));
    }
    Require(name, "frames", frames == rounds / 5u * 2u, std::to_string(frames) + " frames were taken apart");
    Require(name, "worker draws", kept >= rounds * 8u && hits >= rounds * 18u && worker_hits + rounds >= kept,
            "kept " + std::to_string(kept) + ", hits " + std::to_string(hits) + ", of workers " + std::to_string(worker_hits));

    // The same into a depth target alone, without a pixel shader, as Thread_Gpu and the workers draw shadow maps. Each draw adds 1
    // to the stencil, so one that is left out shows; the depth is the last one's.
    {
      auto &registers = scene.registers;
      const auto first_stencil = registers.GetStencilControl();
      const auto first_masks = registers.GetStencilMask();
      constexpr auto add = static_cast<uint8_t>(Prospero::StencilOp::kAddWrap), zero = static_cast<uint8_t>(Prospero::StencilOp::kZero);
      registers.SetRenderTargetMask(0);
      registers.SetShaderMask(0);
      registers.SetModeControl({}); // no offset: the depth is the user word itself
      registers.SetStencilMask({0, 0xff, 0xff, 1, 0, 0xff, 0xff, 1});
      const auto heights = [&](float height) { scene.Height(height); };
      uint32_t whole = 0, depth_kept = 0;
      uint64_t depth_worker_hits = 0, depth_hits = 0;
      asked = 0;
      (void)book.TakeLine({});
      for (uint32_t round = 0; round < 60; round++) {
        scene.Frame();
        registers.SetStencilControl({zero, zero, zero, zero, zero, zero});
        scene.Key(700);
        heights(0.9f);
        draw(mine, 1);
        registers.SetStencilControl({add, add, add, add, add, add});
        scene.Key(701);
        heights(0.8f);
        draw(mine, 2); // opens the pass
        const uint32_t count = 1u + round % 2u;
        heights(0.25f + static_cast<float>(round) / 256.0f); // (All of this run have it: the vertex shader's user data.)
        const auto last = window(count, mine, 12, theirs, 8);
        bool all = true;
        for (uint32_t i = 0; i < count; i++) {
          all = all && workers[i].done == 8 && workers[i].why == nullptr;
        }
        const float at_end = round % 3u == 0 ? 0.25f + static_cast<float>(round) / 256.0f : 0.625f;
        const uint32_t more = round % 3u == 0 ? 0 : 3;
        tail(last, [&] {
          heights(at_end);
          draw(rest, more);
        });
        const auto line_now = book.TakeLine({});
        depth_hits += LineNumber(line_now, "hits=");
        depth_worker_hits += LineNumber(line_now, " mt=worker-hits:");
        Require(name, "check mode", line_now.find(" verify-diff=0/") != std::string::npos, line_now);
        if (!all) { // (A worker gave up: it is DrawForker that would make the rest again.)
          continue;
        }
        whole++;
        depth_kept += 8 * count;
        const auto target = DrawTemplateTestAccess::Targets(scene.executor)[2];
        const auto depths = vulkan.ReadCachedTexel(name, context, target, {}, {Scene::Extent, Scene::Extent, 1});
        const auto stencils = vulkan.ReadCachedTexel(name, context, target, {}, {Scene::Extent, Scene::Extent, 1}, 0, 0, true);
        const uint32_t draws = 2 + 12 + 8 * count + more;
        for (const auto value : depths) {
          Require(name, "depth target alone", std::bit_cast<float>(value) == 0.5f + 0.5f * at_end, // (the viewport)
                 
                  "round " + std::to_string(round) + ": depth " + std::to_string(std::bit_cast<float>(value)) + " in place of " + std::to_string(0.5f + 0.5f * at_end));
        }
        for (const auto value : stencils) {
          Require(name, "depth target alone", value == draws * 0x01010101u,
                  "round " + std::to_string(round) + ": " + std::to_string(value & 0xffu) + " of " + std::to_string(draws) + " draws are there");
        }
      }
      Require(name, "depth target alone", whole >= 40 && depth_worker_hits >= depth_kept * 3 / 4 && depth_hits > 1000,
              std::to_string(whole) + " rounds, " + std::to_string(depth_kept) + " worker draws, " + std::to_string(depth_worker_hits) + " hits of workers, " + std::to_string(depth_hits) + " hits");
      std::printf("[gpu]     %-32s depth target alone: %u whole rounds, %u worker draws, %llu hits, %llu of them by workers\n", name, whole, depth_kept,
                  static_cast<unsigned long long>(depth_hits), static_cast<unsigned long long>(depth_worker_hits));
      registers.SetRenderTargetMask(0xf00f);
      registers.SetShaderMask(0xf00f);
      registers.SetModeControl({.poly_offset_front_enable = true, .poly_offset_back_enable = true});
      registers.SetStencilControl(first_stencil);
      registers.SetStencilMask(first_masks);
      scene.Height(0.5f);
      scene.Key(0);
      for (uint32_t i = 0; i < 3; i++) { // (Another key than before, so new templates for what follows.)
        scene.Frame();
        draw(theirs[0], 2);
        draw(mine, 2);
      }
      asked = 0;
    }

    // A worker that has to give its draw up in the middle: the picture has another layout, which only Thread_Gpu may change.
    for (uint32_t i = 0; i < 8; i++) {
      scene.Frame();
      draw(theirs[0], 1);
      const auto sampled = DrawTemplateTestAccess::Last(scene.executor)->stages[1].images[0].bound_id;
      (void)vulkan.ReadCachedTexel(name, context, sampled);
      draw(mine, 2);
      const auto last = window(1, mine, 6, theirs, 8);
      Require(name, "given up", last == 0 && workers[0].done == 0 && workers[0].why != nullptr,
              "the worker's draw needs no change of layout");
      tail(0, [&] { draw(theirs[0], 8); });
      picture("a draw that a worker gave up", theirs[0], 7);
      draw(mine, 1);
      picture("behind it", mine, 0);
    }
    // A worker that gives its draw up when the template has the new place of one buffer already, but not yet the hash that goes
    // with it: the second buffer has new bytes that only Thread_Gpu may bring to the card. The entry must not be used again:
    // under the old hash the lane's ring still has the old set, with the buffer that is no more.
    constexpr uint64_t first = Scene::Base + 0xd0000, second = Scene::Base + 0xe0000;
    also = [&] {
      scene.Pixel(Scene::Second::Reads);
      scene.Buffer(12, first, 0x3000);
      scene.Buffer(16, second, 0x3000);
    };
    scene.Write(first, 3.0f);
    scene.Write(second, 5.0f);
    for (uint32_t i = 0; i < 4; i++) {
      scene.Frame();
      draw(theirs[0], 2);
      (void)window(1, theirs[0], 2, theirs, 8);
    }
    Require(name, "two buffers", workers[0].done == 8, "the worker does not get through: " + std::string(workers[0].why != nullptr ? workers[0].why : ""));
    colors("two buffers", 0.625f, 3.0f, theirs[0].word + 7 + 5);
    line = book.TakeLine({});
    Require(name, "two buffers", LineNumber(line, " mt=worker-hits:") >= 16, "no template for the worker: " + line);
    const auto both = std::exchange(also, [&] { // Thread_Gpu alone: a larger buffer takes the first one in, then the game writes.
      scene.Pixel(Scene::Second::None);
      scene.Buffer(12, first - 0x8000, 0x6000);
    });
    draw(mine, 1);
    scene.Write(first, 77.0f);
    draw(mine, 1);
    also = both;
    set(theirs[0], 0);
    scene.Write(second, 6.0f);
    also = nullptr;
    scene.Pixel(Scene::Second::None);
    scene.Frame();
    draw(mine, 1); // opens the pass
    also = both;
    set(theirs[0], 0);
    (void)window(1, mine, 0, theirs, 8);
    Require(name, "given up between two buffers", workers[0].done == 0 && std::string_view(workers[0].why) == "buffer upload",
            "done " + std::to_string(workers[0].done) + ": " + (workers[0].why != nullptr ? workers[0].why : "not given up"));
    draw(theirs[0], 2); // Thread_Gpu makes it, and brings the bytes.
    (void)window(1, theirs[0], 2, theirs, 8);
    Require(name, "behind it", workers[0].done == 8, "the worker does not get through");
    colors("the worker's draws behind it", 0.625f, 77.0f, theirs[0].word + 7 + 6);
    also = nullptr;
    scene.Pixel(Scene::Second::None);
    line = book.TakeLine({});
    Require(name, "check mode", line.find(" verify-diff=0/") != std::string::npos, line);
    for (const auto &[why, times] : quiesced) {
      std::printf("[gpu]     %-32s %u of %llu windows dropped: %s\n", name, times, static_cast<unsigned long long>(windows), why.c_str());
    }
    std::printf("[gpu]     %-32s %llu windows, %llu worker draws, %llu hits, %llu of them by workers; last reason: %s\n%s", name,
                static_cast<unsigned long long>(windows), static_cast<unsigned long long>(kept), static_cast<unsigned long long>(hits),
                static_cast<unsigned long long>(worker_hits), workers[0].why != nullptr ? workers[0].why : "none", line.c_str());
    Require(name, "windows", quiesced.empty(), "a hit changed shared state beside the workers");
    g_fork_test_workers = nullptr;
  }
  g_fork_on = g_fork_read_only = false;
  while (CardMemory::GiveBackKept(graphics->allocator, {GiveBack::Most, 0}, UINT64_MAX).entries != 0) {
  }
  graphics->DestroyAllocator();
  std::printf("[gpu]     %-32s ok\n", name);
}

// Descriptor buffers without a template: every draw and compute step takes its descriptors from the ring.
// (--descriptor-buffer-only)
void CheckDescriptorBuffer(VulkanHarness &vulkan) {
  constexpr const char *name = "DescriptorBuffer";
  auto graphics = std::make_unique<GraphicContext>();
  vulkan.OwnContext(*graphics);
  {
    DrawTemplateScene scene(*graphics);
    auto &heap = scene.context.GetDescriptorHeap();
    Require(name, "on", heap.DescriptorBufferActive(), "descriptor buffers are off");
    const auto picture = [&](const char *step, float red, float green, float blue) {
      for (uint32_t target = 0; target < 2; target++) {
        const auto pixels = vulkan.ReadCachedTexel(name, scene.context, DrawTemplateTestAccess::Targets(scene.executor)[target], {},
                                                   {DrawTemplateScene::Extent, DrawTemplateScene::Extent, 1});
        const std::array<float, 4> wanted{red, green, blue, 1.0f};
        for (size_t i = 0; i < pixels.size(); i++) {
          Require(name, step, std::bit_cast<float>(pixels[i]) == wanted[i % 4],
                  "target " + std::to_string(target) + ", value " + std::to_string(i) + ": " +
                      std::to_string(std::bit_cast<float>(pixels[i])) + " in place of " + std::to_string(wanted[i % 4]));
        }
      }
    };
    using Second = DrawTemplateScene::Second;
    scene.Draw();
    picture("first draw", 0.25f, 0.125f, 0.75f);
    for (uint32_t i = 0; i < 24; i++) { // Draws and compute steps in turn, with other pictures, buffers and user data.
      const bool other = i % 3u == 1;
      const auto value = static_cast<float>(i);
      scene.Picture(other ? DrawTemplateScene::OtherTexture : DrawTemplateScene::Texture);
      scene.Word(value);
      const auto pixel = static_cast<Second>(i % 4u);
      scene.Pixel(pixel);
      scene.Buffer(16, pixel == Second::Writes ? DrawTemplateScene::Written + 0x1000 : DrawTemplateScene::Constants, 16);
      if (i % 2u == 1) { // Green is what the compute step has written just now.
        scene.Compute(value + 200.0f);
        scene.Buffer(12, DrawTemplateScene::Written, 64);
      } else {
        scene.Buffer(12, DrawTemplateScene::Constants + (i % 8u) * 4u, 4);
      }
      scene.Draw();
      picture("draws and compute steps", other ? 0.625f : 0.25f,
              i % 2u == 1 ? value + 200.0f : 0.5f + static_cast<float>(i % 8u),
              pixel == Second::Reads || pixel == Second::ManyWords ? value + 0.5f : value);
      if (i % 5u == 4) {
        scene.scheduler.Finish();
      }
    }
    scene.Pixel(Second::None);
    scene.Picture(DrawTemplateScene::Texture);
    scene.Buffer(12, DrawTemplateScene::Constants, 4);

    // The ring is full of this submission's own sets when the second set of a draw comes: the first one is in the old ring.
    auto filler = [&, next = uint64_t{0}](vk::DeviceSize bytes) mutable {
      std::vector<uint8_t> block(bytes);
      next++;
      std::memcpy(block.data(), &next, sizeof(next));
      return heap.CommitDescriptorBlock({}, block, bytes, scene.scheduler.CurrentTick());
    };
    const auto align = std::max<vk::DeviceSize>(heap.DescriptorBufferAlignment(), 64);
    const auto fill_to = [&](uint64_t left) { // All but `left` bytes of the ring are of this submission.
      const auto generation = heap.DescriptorBufferGeneration();
      DrawTemplateTestAccess::Reclaim(heap, scene.scheduler.CurrentTick());
      const auto end = DrawTemplateTestAccess::RingUsed(heap) + DrawTemplateTestAccess::RingBytes(heap) - left;
      while (DrawTemplateTestAccess::RingUsed(heap) + 131072 < end) {
        (void)filler(65536);
      }
      while (DrawTemplateTestAccess::RingUsed(heap) + align <= end) {
        (void)filler(align);
      }
      Require(name, "full ring", heap.DescriptorBufferGeneration() == generation, "a new ring too early");
    };
    // (Another draw first, so that the sets are new ones, and once more to see how many bytes the two take.)
    scene.Word(1.0f);
    scene.Corners(DrawTemplateScene::SmallCorners);
    scene.Buffer(12, DrawTemplateScene::Constants + 4, 4);
    const auto before = DrawTemplateTestAccess::RingUsed(heap);
    scene.Draw();
    const auto both = DrawTemplateTestAccess::RingUsed(heap) - before;
    Require(name, "two sets", both >= 2 * align, "the draw has no two sets in the ring");
    scene.scheduler.Finish();
    uint32_t split = 0;
    for (uint64_t left = align; left < both; left += align) {
      const auto generation = heap.DescriptorBufferGeneration();
      fill_to(left);
      scene.Corners(DrawTemplateScene::Base + 0x34000);
      scene.Buffer(12, DrawTemplateScene::Constants + (8 + left / align % 4) * 4, 4);
      scene.Word(static_cast<float>(left));
      scene.Draw();
      Require(name, "full ring", heap.DescriptorBufferGeneration() != generation, "the ring did not grow");
      picture("a new ring between two sets", 0.25f, 8.5f + static_cast<float>(left / align % 4), static_cast<float>(left));
      split++;
    }
    std::printf("[gpu]     %-32s %u draws with a new ring, now %llu KiB\n", name, split,
                static_cast<unsigned long long>(DrawTemplateTestAccess::RingBytes(heap) / 1024u));

    // A set that is taken again is in use again: the ring may not write over it before the card is done with it.
    std::vector<uint8_t> kept(align, 0x58); // (No filler falls on its place in the heap's table of blocks.)
    const auto place = heap.CommitDescriptorBlock({}, kept, align, scene.scheduler.CurrentTick());
    scene.scheduler.Finish(); // The card is done with it.
    const auto ring = DrawTemplateTestAccess::RingBytes(heap);
    const auto start = DrawTemplateTestAccess::RingUsed(heap);
    // As far as the ring goes, over several submissions that end, until it looks for room again behind the block.
    while (DrawTemplateTestAccess::RingUsed(heap) + 3 * 65536 < start + ring / 2) {
      (void)filler(65536);
    }
    scene.scheduler.Finish();
    DrawTemplateTestAccess::Reclaim(heap, scene.scheduler.CurrentTick());
    const auto generation = heap.DescriptorBufferGeneration();
    const auto used = DrawTemplateTestAccess::RingUsed(heap);
    const auto again = heap.CommitDescriptorBlock({}, kept, align, scene.scheduler.CurrentTick());
    Require(name, "set in use", again == place && DrawTemplateTestAccess::RingUsed(heap) == used,
            "the set was not taken again: at " + std::to_string(again) + ", before at " + std::to_string(place) + ", ring " +
                std::to_string(ring) + ", used " + std::to_string(start) + " and " + std::to_string(used) + ", now " +
                std::to_string(DrawTemplateTestAccess::RingUsed(heap)));
    for (uint64_t bytes = 0; bytes < ring && heap.DescriptorBufferGeneration() == generation; bytes += 65536) {
      const auto at = filler(65536);
      Require(name, "set in use", heap.DescriptorBufferGeneration() != generation || at > place || at + 65536 <= place,
              "the ring writes over a set that a draw of this submission uses");
    }
  }
  while (CardMemory::GiveBackKept(graphics->allocator, {GiveBack::Most, 0}, UINT64_MAX).entries != 0) {
  }
  graphics->DestroyAllocator();
  std::printf("[gpu]     %-32s ok\n", name);
}

} // namespace Libs::Graphics
