// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_UIKEEP_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_UIKEEP_H_

#include "graphics/host_gpu/vulkanCommon.h"

#include <cstdint>

namespace Libs::Graphics {
struct GraphicContext;
} // namespace Libs::Graphics

// Keeps the game's menus, HUD and text out of the frames that frame generation makes. AMD's and NVIDIA's code get
// the finished picture, with the menus in it, and the motion vectors of the scene behind them: they move a letter
// along with whatever passes behind it (#17: "Resume" and the rest of the pause menu smeared). The game does not
// hand out its menus as a picture of their own, so they are found in the finished one: a pixel that stays where it
// was although the motion vectors say it moved on was drawn over the scene (ui_keep_find.comp).
//   AMD:    the generated frame gets them back where both real frames have them (Restore).
//   NVIDIA: they go to DLSS-G as the layer it puts over its generated frames (Layer).
// The real frames are not touched. A menu that slides or fades is not found until it stands still.
//
// KYTY_FRAMEGEN_KEEP_UI=0 turns it off.
namespace Libs::Graphics::UiKeep {

// A frame's motion vectors, in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL for compute shaders.
struct Motion {
	vk::ImageView view     = nullptr;
	uint32_t      width    = 0; // the part in use: the render size
	uint32_t      height   = 0;
	float         scale[2] = {1.0f, 1.0f}; // to pixels of the render size
	bool          step     = true;         // from the frame shown before this one
};

[[nodiscard]] bool Enabled();

// Records the search for a new frame. picture: the finished frame, in VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
// target: the game's picture on it. False when nothing was found out: Restore() and Layer() do nothing then.
bool Find(GraphicContext& graphics, vk::CommandBuffer command, vk::Image picture, vk::Format format,
          vk::Extent2D extent, vk::Rect2D target, const Motion& motion);
// No generated frame goes with this one, or its motion vectors are missing: the next Find() starts anew.
void Forget();

// Records the repair of a generated frame, which is in VK_IMAGE_LAYOUT_GENERAL and stays there.
void Restore(vk::CommandBuffer command, vk::Image generated, vk::Format format);
// Draws the kept pixels into the attachment `target` (in eColorAttachmentOptimal), transparent everywhere else.
bool Layer(vk::CommandBuffer command, vk::ImageView target, vk::Format format);

// The device must be done with everything recorded here.
void Release();

} // namespace Libs::Graphics::UiKeep

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_UIKEEP_H_
