// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_SYSTEMOVERLAY_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_SYSTEMOVERLAY_H_

#include "common/common.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>

union SDL_Event;
struct SDL_Window;

namespace Libs::Graphics {

struct GraphicContext;

struct SystemOverlayVisualState {
	bool     active;
	uint64_t revision;
	// A dialog or menu is open: the presenter keeps redrawing it between game frames. The info
	// display (F2) alone is drawn with the game's own frames.
	bool     interactive = false;
};

void                     InitializeSplashScreen(const std::filesystem::path& sce_sys);
void                     HideSplashScreen();
void                     InitializeSystemOverlayInput(SDL_Window* window);
void                     ShutdownSystemOverlayInput();
bool                     ProcessSystemOverlayInput(const SDL_Event& event);
SystemOverlayVisualState GetSystemOverlayVisualState() noexcept;
void                     NotifyTrophyUnlocked(std::string_view name, int32_t grade,
                                              std::span<const std::byte> icon_png);

// Called at the game's start (see the .cpp): the credit notices, only when PORTHEON runs the engine.
void                     ShowCreditNotice();

// The intro card with the credits: at the game's start on every build, and (asked) from the menu's Credits row.
void                     ShowIntro(bool asked = false);

// Something the player chose did not start, or stopped: says so on screen for a moment, and what helps. Any thread.
enum class SwitchedOff : uint32_t { Dlss, Fsr, FrameGeneration };
void                     ShowOffNotice(SwitchedOff what);

// Two players: a player's controller went or came back. On screen for some seconds; a newer note takes its place. Any thread.
void                     ShowPlayerNote(std::string title, std::string text);
// Shows what the controller code has to say about the players, if anything (Controller::TakePlayerNote).
void                     ShowPlayers();

class SystemOverlay final {
public:
	explicit SystemOverlay(GraphicContext& graphics);
	~SystemOverlay();
	KYTY_CLASS_NO_COPY(SystemOverlay);

	[[nodiscard]] bool PrepareFrame(vk::Extent2D extent, vk::Format format, uint32_t image_count);
	void               Record(vk::CommandBuffer command, vk::ImageView target);
	void               ReleaseVulkan();

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_SYSTEMOVERLAY_H_
