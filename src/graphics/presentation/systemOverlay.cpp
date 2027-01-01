// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/presentation/systemOverlay.h"

#include <SDL3/SDL.h>

#include "common/assert.h"
#include "common/emulatorConfig.h"
#include "common/settingsFile.h"
#include "common/file.h"
#include "common/hostLauncher.h"
#include "common/logging/log.h"
#include "common/stringUtils.h"
#include "common/switches.h"
#include "gpu_blit_shaders/gpu_imgui_hdr_spv.h"
#include "graphics/host_gpu/cardMemory.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/presentation/ddsImage.h"
#include "graphics/presentation/performanceOverlay.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_vulkan.h"
#include "kytyGitVersion.h"
#include "libs/controller.h"
#include "libs/dialog.h"
#include "libs/ime.h"
#include "libs/imeDialog.h"
#include "loader/systemContent.h"
#include "stb_image.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fmt/format.h>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace Libs::Graphics {

namespace {

using Clock = std::chrono::steady_clock;

namespace CoreIme      = Libs::Ime;
namespace DialogIme    = Libs::Dialog::ImeDialog;
namespace SystemDialog = Libs::Dialog::SystemDialog;

namespace Ime {

using Type           = ImeCommon::Type;
using EnterLabel     = ImeCommon::EnterLabel;
using Alignment      = ImeCommon::Alignment;
using ExternalAction = ImeCommon::ExternalAction;
using ExternalInput  = ImeCommon::ExternalInput;
using HostSnapshot   = ImeCommon::HostSnapshot;

constexpr uint32_t OPTION_MULTILINE            = ImeCommon::OPTION_MULTILINE;
constexpr uint32_t OPTION_NO_AUTO_CAPITALIZE   = ImeCommon::OPTION_NO_AUTO_CAPITALIZE;
constexpr uint32_t OPTION_PASSWORD             = ImeCommon::OPTION_PASSWORD;
constexpr uint32_t OPTION_FIXED_POSITION       = ImeCommon::OPTION_FIXED_POSITION;
constexpr uint32_t OPTION_DISABLE_POSITION_ADJ = ImeCommon::OPTION_DISABLE_POSITION_ADJUST;
constexpr uint32_t OPTION_USE_OVER_2K          = ImeCommon::OPTION_USE_OVER_2K;
constexpr uint32_t DISABLE_DEVICE_CONTROLLER   = ImeCommon::DISABLE_DEVICE_CONTROLLER;
constexpr uint32_t DISABLE_DEVICE_EXT_KEYBOARD = ImeCommon::DISABLE_DEVICE_EXT_KEYBOARD;
constexpr uint64_t CORE_GENERATION_BIT         = uint64_t {1} << 63;

uint64_t PackCoreGeneration(uint64_t generation) {
	return generation | CORE_GENERATION_BIT;
}

bool IsCoreGeneration(uint64_t generation) {
	return (generation & CORE_GENERATION_BIT) != 0;
}

uint64_t UnpackGeneration(uint64_t generation) {
	return generation & ~CORE_GENERATION_BIT;
}

bool GetHostSnapshot(HostSnapshot* snapshot) {
	if (snapshot == nullptr) {
		return false;
	}
	if (CoreIme::GetHostSnapshot(snapshot)) {
		snapshot->generation = PackCoreGeneration(snapshot->generation);
		return true;
	}
	return DialogIme::GetHostSnapshot(snapshot);
}

bool HostInsertText(uint64_t generation, std::u16string_view text) {
	return IsCoreGeneration(generation)
	           ? CoreIme::HostInsertText(UnpackGeneration(generation), text)
	           : DialogIme::HostInsertText(generation, text);
}

bool HostBackspace(uint64_t generation) {
	return IsCoreGeneration(generation) ? CoreIme::HostBackspace(UnpackGeneration(generation))
	                                    : DialogIme::HostBackspace(generation);
}

bool HostAccept(uint64_t generation) {
	return IsCoreGeneration(generation) ? CoreIme::HostAccept(UnpackGeneration(generation))
	                                    : DialogIme::HostAccept(generation);
}

bool HostCancel(uint64_t generation) {
	return IsCoreGeneration(generation) ? CoreIme::HostCancel(UnpackGeneration(generation))
	                                    : DialogIme::HostCancel(generation);
}

bool HostQueueExternalInput(uint64_t generation, ExternalInput input) {
	return IsCoreGeneration(generation)
	           ? CoreIme::HostQueueExternalInput(UnpackGeneration(generation), std::move(input))
	           : DialogIme::HostQueueExternalInput(generation, std::move(input));
}

} // namespace Ime

enum class OverlayKind : uint8_t { None, Ime, Dialog, Settings };

// The emulator settings panel, toggled with F2. The generation changes on every open and close,
// so each opening is a new session and the presenter redraws when it closes.
std::atomic<bool>     g_settings_open {false};
std::atomic<uint64_t> g_settings_generation {0};
// Bumped when F2 shows or hides the info display, so the presenter redraws.
std::atomic<uint64_t> g_hud_generation {0};

struct OverlaySession {
	OverlayKind kind       = OverlayKind::None;
	uint64_t    generation = 0;

	bool operator==(const OverlaySession&) const = default;
};

struct OverlaySnapshot {
	OverlaySession             session;
	Ime::HostSnapshot          ime;
	SystemDialog::HostSnapshot dialog;
};

bool GetOverlaySnapshot(OverlaySnapshot* snapshot) {
	if (SystemDialog::GetHostSnapshot(&snapshot->dialog)) {
		snapshot->session = {OverlayKind::Dialog, snapshot->dialog.generation};
		return true;
	}
	if (Ime::GetHostSnapshot(&snapshot->ime)) {
		snapshot->session = {OverlayKind::Ime, snapshot->ime.generation};
		return true;
	}
	if (g_settings_open.load(std::memory_order_acquire)) {
		snapshot->session = {OverlayKind::Settings,
		                     g_settings_generation.load(std::memory_order_acquire)};
		return true;
	}
	snapshot->session = {};
	return false;
}

constexpr size_t INPUT_QUEUE_CAPACITY = 128;

enum class InputKind : uint8_t {
	Button,
	Axis,
	MousePosition,
	MouseButton,
	MouseWheel,
	ResetController,
	Key // A keyboard navigation key for the settings panel; id is the ImGuiKey.
};

struct InputEvent {
	InputKind      kind;
	OverlaySession session;
	int            id;
	float          x;
	float          y;
};

struct VisibilityUpdate {
	OverlaySession session;
	bool           visible;
	bool           capture_controller;
	bool           capture_keyboard;
	bool           text_input;
	bool           multiline;
};

std::atomic<Uint32>          g_visibility_event {static_cast<Uint32>(-1)};
std::mutex                   g_visibility_mutex;
std::mutex                   g_input_mutex;
std::deque<InputEvent>       g_input_events;
std::deque<VisibilityUpdate> g_visibility_updates;
size_t                       g_missing_visibility_wakeups = 0;
bool                         g_input_reset_requested      = false;
uint16_t                     g_last_external_keycode      = 0;
uint32_t                     g_last_external_status       = 0;
OverlaySession               g_input_session;
bool                         g_input_active               = false;
bool                         g_input_controller           = false;
bool                         g_input_keyboard             = false;
bool                         g_input_multiline            = false;
bool                         g_input_lifecycle_active     = false;
bool                         g_controller_captured        = false;
OverlaySession               g_session;
SDL_Window*                  g_input_window               = nullptr;
struct TrophyNotification {
	std::string            name;
	int32_t                grade;
	std::vector<std::byte> icon_png;
};
std::mutex                     g_trophy_notification_mutex;
std::deque<TrophyNotification> g_trophy_notifications;
std::atomic<bool>              g_trophy_notification_active {false};
// The credit notices (see ShowCreditNotice): when the first came on screen, and how many are done.
std::atomic<bool>              g_credit_notices {false};
std::atomic<Clock::duration::rep> g_credit_first_shown {0};
std::atomic<uint32_t>          g_credit_done {0};
// The intro card with the credits (ShowIntro): once at the start on every build, and again when the player picks
// Credits in the menu. It does not ask whether PORTHEON runs the engine.
std::atomic<bool>                 g_intro_active {false};
std::atomic<bool>                 g_intro_asked {false}; // from the menu's Credits row, not the one at the start
std::atomic<Clock::duration::rep> g_intro_first_shown {0};
[[nodiscard]] bool             CreditNoticeActive() noexcept;
[[nodiscard]] bool             NoticeActive() noexcept;
std::array<std::filesystem::path, 2> g_splash_paths;
std::atomic<bool>                    g_splash_active {false};
std::atomic<Clock::duration::rep>    g_splash_hidden_at {0};
bool                                 g_splash_fast = false;

std::vector<std::string_view> WrapTrophyTitle(std::string_view text, float font_size, float width) {
	std::vector<std::string_view> lines;
	auto* const                  font = ImGui::GetFont();
	for (;;) {
		const auto newline   = text.find('\n');
		const auto paragraph = text.substr(0, newline);
		auto       line      = paragraph.substr(0, 0);
		for (auto start = paragraph.find_first_not_of(" \t\r"); start != std::string_view::npos;) {
			const auto end  = std::min(paragraph.find_first_of(" \t\r", start), paragraph.size());
			const auto word = paragraph.substr(start, end - start);
			const std::string_view candidate(line.empty() ? word.begin() : line.begin(),
			                                 word.end());
			// Keep an oversized word intact; the toast's clip rectangle handles overflow.
			if (!line.empty() && font->CalcTextSizeA(font_size, std::numeric_limits<float>::max(),
			                                       0.0f, candidate.data(),
			                                       candidate.data() + candidate.size()).x > width) {
				lines.push_back(line);
				line = word;
			} else {
				line = candidate;
			}
			start = paragraph.find_first_not_of(" \t\r", end);
		}
		lines.push_back(line);
		if (newline == std::string_view::npos) {
			return lines;
		}
		text.remove_prefix(newline + 1);
	}
}

void ClearInputEvents() {
	std::scoped_lock lock(g_input_mutex);
	g_input_events.clear();
	g_input_reset_requested = false;
}

void QueueInput(InputEvent event) {
	std::scoped_lock lock(g_input_mutex);
	const bool       replaceable =
	    event.kind == InputKind::Axis || event.kind == InputKind::MousePosition;
	if (replaceable && !g_input_events.empty()) {
		auto& last = g_input_events.back();
		if (last.session == event.session && last.kind == event.kind && last.id == event.id) {
			last = event;
			return;
		}
	}
	if (g_input_events.size() == INPUT_QUEUE_CAPACITY) {
		g_input_events.clear();
		g_input_reset_requested = true;
	}
	g_input_events.push_back(event);
}

void RetryVisibilityWakeup() {
	const Uint32 type = g_visibility_event.load(std::memory_order_acquire);
	if (type == static_cast<Uint32>(-1)) {
		return;
	}
	std::scoped_lock lock(g_input_mutex);
	if (g_missing_visibility_wakeups == 0) {
		return;
	}
	SDL_Event event {};
	event.type = type;
	if (SDL_PushEvent(&event)) {
		g_missing_visibility_wakeups--;
	}
}

void RefreshVisibility() {
	std::scoped_lock visibility_lock(g_visibility_mutex);
	if (!g_input_lifecycle_active) {
		return;
	}
	OverlaySnapshot snapshot;
	const bool      visible = GetOverlaySnapshot(&snapshot);
	if (snapshot.session == g_session) {
		return;
	}
	g_session               = snapshot.session;
	bool capture_controller = false;
	bool capture_keyboard   = false;
	bool text_input         = false;
	bool multiline          = false;
	if (snapshot.session.kind == OverlayKind::Dialog ||
	    snapshot.session.kind == OverlayKind::Settings) {
		capture_controller = true;
		capture_keyboard   = true;
	} else if (snapshot.session.kind == OverlayKind::Ime) {
		capture_controller = (snapshot.ime.disable_device & Ime::DISABLE_DEVICE_CONTROLLER) == 0;
		capture_keyboard   = (snapshot.ime.disable_device & Ime::DISABLE_DEVICE_EXT_KEYBOARD) == 0;
		text_input         = capture_keyboard;
		multiline          = (snapshot.ime.option & Ime::OPTION_MULTILINE) != 0;
	}
	const bool was_controller = std::exchange(g_controller_captured, capture_controller);
	if (capture_controller || was_controller) {
		Controller::ResetInputState();
	}
	const Uint32 type = g_visibility_event.load(std::memory_order_acquire);
	if (type != static_cast<Uint32>(-1)) {
		SDL_Event event {};
		event.type = type;
		std::scoped_lock input_lock(g_input_mutex);
		g_visibility_updates.push_back({snapshot.session, visible, capture_controller,
		                                capture_keyboard, text_input, multiline});
		if (g_missing_visibility_wakeups != 0 || !SDL_PushEvent(&event)) {
			g_missing_visibility_wakeups++;
		}
	}
}

void SetSettingsOpen(bool open) {
	if (g_settings_open.load(std::memory_order_acquire) == open) {
		return;
	}
	g_settings_generation.fetch_add(1, std::memory_order_acq_rel);
	g_settings_open.store(open, std::memory_order_release);
	RefreshVisibility();
}

void OnCoreVisibilityChanged(bool, uint64_t) {
	RefreshVisibility();
}

void OnDialogVisibilityChanged(bool, uint64_t) {
	RefreshVisibility();
}

uint32_t ExternalKeyStatus(SDL_Keymod modifiers, bool character_valid) {
	uint32_t status = 0x00000001 | (character_valid ? 0x00000002 : 0);
	if ((modifiers & SDL_KMOD_LCTRL) != 0) status |= 0x00000100;
	if ((modifiers & SDL_KMOD_LSHIFT) != 0) status |= 0x00000200;
	if ((modifiers & SDL_KMOD_LALT) != 0) status |= 0x00000400;
	if ((modifiers & SDL_KMOD_LGUI) != 0) status |= 0x00000800;
	if ((modifiers & SDL_KMOD_RCTRL) != 0) status |= 0x00001000;
	if ((modifiers & SDL_KMOD_RSHIFT) != 0) status |= 0x00002000;
	if ((modifiers & SDL_KMOD_RALT) != 0) status |= 0x00004000;
	if ((modifiers & SDL_KMOD_RGUI) != 0) status |= 0x00008000;
	if ((modifiers & SDL_KMOD_NUM) != 0) status |= 0x00010000;
	if ((modifiers & SDL_KMOD_CAPS) != 0) status |= 0x00020000;
	return status;
}

Ime::ExternalInput MakeExternalInput(Ime::ExternalAction action, uint16_t keycode,
                                     uint32_t status) {
	Ime::ExternalInput input {};
	input.key.keycode = keycode;
	input.key.status  = status;
	input.key.type    = 4;
	input.action      = action;
	return input;
}

std::u16string Utf8ToUtf16(std::string_view text) {
	std::u16string result;
	result.reserve(text.size());
	for (size_t i = 0; i < text.size();) {
		const auto first     = static_cast<uint8_t>(text[i++]);
		uint32_t   codepoint = 0;
		uint32_t   remaining = 0;
		if (first < 0x80) {
			codepoint = first;
		} else if ((first & 0xe0) == 0xc0) {
			codepoint = first & 0x1f;
			remaining = 1;
		} else if ((first & 0xf0) == 0xe0) {
			codepoint = first & 0x0f;
			remaining = 2;
		} else if ((first & 0xf8) == 0xf0) {
			codepoint = first & 0x07;
			remaining = 3;
		} else {
			continue;
		}
		if (i + remaining > text.size()) {
			break;
		}
		bool valid = true;
		for (uint32_t j = 0; j < remaining; j++) {
			const auto next = static_cast<uint8_t>(text[i++]);
			if ((next & 0xc0) != 0x80) {
				valid = false;
				break;
			}
			codepoint = (codepoint << 6) | (next & 0x3f);
		}
		if (!valid || codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff)) {
			continue;
		}
		if (codepoint <= 0xffff) {
			result.push_back(static_cast<char16_t>(codepoint));
		} else {
			codepoint -= 0x10000;
			result.push_back(static_cast<char16_t>(0xd800 + (codepoint >> 10)));
			result.push_back(static_cast<char16_t>(0xdc00 + (codepoint & 0x3ff)));
		}
	}
	return result;
}

std::string VisibleText(const Ime::HostSnapshot& snapshot, size_t max_units) {
	const size_t cursor        = std::min<size_t>(snapshot.cursor, snapshot.text.size());
	const size_t payload_units = max_units > 4 ? max_units - 4 : 1;
	size_t       begin         = cursor > payload_units / 2 ? cursor - payload_units / 2 : 0;
	size_t       end           = std::min(snapshot.text.size(), begin + payload_units);
	if (end == snapshot.text.size() && end - begin < payload_units) {
		begin = end > payload_units ? end - payload_units : 0;
	}
	if (begin > 0 && snapshot.text[begin] >= 0xdc00 && snapshot.text[begin] <= 0xdfff) {
		begin--;
	}
	if (end < snapshot.text.size() && end > begin && snapshot.text[end - 1] >= 0xd800 &&
	    snapshot.text[end - 1] <= 0xdbff) {
		end--;
	}

	std::u16string visible;
	if (begin != 0) {
		visible.push_back(u'\u2026');
	}
	const size_t caret = visible.size() + cursor - begin;
	if ((snapshot.option & Ime::OPTION_PASSWORD) != 0) {
		visible.append(end - begin, u'*');
	} else {
		visible.append(snapshot.text, begin, end - begin);
		std::replace(visible.begin(), visible.end(), u'\n', u'\u21b5');
		std::replace(visible.begin(), visible.end(), u'\r', u'\u21b5');
	}
	visible.insert(std::min(caret, visible.size()), 1, u'|');
	if (end != snapshot.text.size()) {
		visible.push_back(u'\u2026');
	}
	return Common::Utf16ToUtf8(visible.c_str());
}

const char* EnterLabel(Ime::EnterLabel label) {
	switch (label) {
		case Ime::EnterLabel::Send: return "Send";
		case Ime::EnterLabel::Search: return "Search";
		case Ime::EnterLabel::Go: return "Go";
		default: return "Done";
	}
}

float AlignmentPivot(Ime::Alignment alignment) {
	switch (alignment) {
		case Ime::Alignment::Start: return 0.0f;
		case Ime::Alignment::End: return 1.0f;
		default: return 0.5f;
	}
}

ImGuiKey ControllerButtonToKey(int button) {
	switch (button) {
		case SDL_GAMEPAD_BUTTON_SOUTH: return ImGuiKey_GamepadFaceDown;
		case SDL_GAMEPAD_BUTTON_EAST: return ImGuiKey_GamepadFaceRight;
		case SDL_GAMEPAD_BUTTON_WEST: return ImGuiKey_GamepadFaceLeft;
		case SDL_GAMEPAD_BUTTON_NORTH: return ImGuiKey_GamepadFaceUp;
		case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
		case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
		case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
		case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
		default: return ImGuiKey_None;
	}
}

PFN_vkVoidFunction LoadVulkanFunction(const char* name, void* user_data) {
	auto& graphics = *static_cast<GraphicContext*>(user_data);
	return CardMemory::CountedFunction(name, graphics.instance.getProcAddr(name));
}

void CheckVulkanResult(VkResult result) {
	if (result != VK_SUCCESS) {
		std::printf("overlay: Vulkan error %d\n", static_cast<int>(result));
		std::fflush(stdout);
	}
	if (result == VK_ERROR_DEVICE_LOST) {
		// The submit thread sees the same loss, reports it and ends the process.
		std::this_thread::sleep_for(std::chrono::seconds(5));
	}
	EXIT_IF(result != VK_SUCCESS);
}

} // namespace

void InitializeSplashScreen(const std::filesystem::path& sce_sys) {
	const auto language = Config::GetConsoleLanguage();
	for (size_t i = 0; i < g_splash_paths.size(); ++i) {
		auto& path = g_splash_paths[i];
		path       = sce_sys / fmt::format("pic{}_{:02}.dds", i + 1, language);
		if (!Common::File::IsFileExisting(path)) {
			path = sce_sys / fmt::format("pic{}.dds", i + 1);
		}
	}
	int32_t attribute = 0;
	Loader::SystemContentParamSfoGetInt("ATTRIBUTE3", &attribute);
	g_splash_fast = (attribute & 0x1000) != 0;
	g_splash_hidden_at.store(0, std::memory_order_release);
	g_splash_active.store(Common::File::IsFileExisting(g_splash_paths[0]) &&
	                          Common::File::IsFileExisting(g_splash_paths[1]),
	                      std::memory_order_release);
}

void HideSplashScreen() {
	Clock::duration::rep expected = 0;
	g_splash_hidden_at.compare_exchange_strong(expected, Clock::now().time_since_epoch().count());
}

void InitializeSystemOverlayInput(SDL_Window* window) {
	EXIT_IF(window == nullptr);
	const Uint32 type = SDL_RegisterEvents(1);
	EXIT_IF(type == static_cast<Uint32>(-1));
	g_input_window = window;
	{
		std::scoped_lock lock(g_visibility_mutex);
		g_input_lifecycle_active = true;
		g_visibility_event.store(type, std::memory_order_release);
	}
	CoreIme::SetVisibilityCallback(OnCoreVisibilityChanged);
	DialogIme::SetVisibilityCallback(OnDialogVisibilityChanged);
	SystemDialog::SetVisibilityCallback(RefreshVisibility);
	RefreshVisibility();
}

void ShutdownSystemOverlayInput() {
	g_splash_active.store(false, std::memory_order_release);
	CoreIme::SetVisibilityCallback(nullptr);
	DialogIme::SetVisibilityCallback(nullptr);
	SystemDialog::SetVisibilityCallback(nullptr);
	{
		std::scoped_lock lock(g_visibility_mutex);
		g_input_lifecycle_active = false;
		g_session                = {};
		if (std::exchange(g_controller_captured, false)) {
			Controller::ResetInputState();
		}
		g_visibility_event.store(static_cast<Uint32>(-1), std::memory_order_release);
	}
	ClearInputEvents();
	{
		std::scoped_lock lock(g_input_mutex);
		g_visibility_updates.clear();
		g_missing_visibility_wakeups = 0;
	}
	g_input_active     = false;
	g_input_session    = {};
	g_input_controller = false;
	g_input_keyboard   = false;
	g_input_multiline  = false;
	if (g_input_window != nullptr && SDL_TextInputActive(g_input_window)) {
		SDL_StopTextInput(g_input_window);
	}
	g_input_window = nullptr;
}

SystemOverlayVisualState GetSystemOverlayVisualState() noexcept {
	const auto core   = CoreIme::GetVisualState();
	const auto dialog = DialogIme::GetVisualState();
	const auto system        = SystemDialog::GetVisualState();
	const bool trophy_active = g_trophy_notification_active.load(std::memory_order_acquire) ||
	                           NoticeActive();
	const bool splash        = g_splash_active.load(std::memory_order_acquire);
	const bool interactive   = core.active || dialog.active || system.active ||
	                         g_settings_open.load(std::memory_order_acquire);
	// A trophy notification and the info display are drawn with the game's own frames.
	return {interactive || trophy_active || splash || g_hud.active.load(std::memory_order_relaxed),
	        core.revision + dialog.revision + system.revision + (trophy_active ? 1u : 0u) +
	            g_settings_generation.load(std::memory_order_acquire) +
	            g_hud_generation.load(std::memory_order_acquire) + (splash ? 2u : 0u) + PerformanceOverlayRevision(),
	        interactive};
}

bool ProcessSystemOverlayInput(const SDL_Event& event) {
	RetryVisibilityWakeup();
	if (event.type == g_visibility_event.load(std::memory_order_acquire)) {
		VisibilityUpdate update {};
		{
			std::scoped_lock lock(g_input_mutex);
			if (g_visibility_updates.empty()) {
				return true;
			}
			update = g_visibility_updates.front();
			g_visibility_updates.pop_front();
		}
		ClearInputEvents();
		g_last_external_keycode = 0;
		g_last_external_status  = 0;
		g_input_session         = update.session;
		g_input_active          = update.visible;
		g_input_controller      = update.capture_controller;
		g_input_keyboard        = update.capture_keyboard;
		g_input_multiline       = update.multiline;
		if (update.text_input) {
			SDL_StartTextInput(g_input_window);
		} else if (SDL_TextInputActive(g_input_window)) {
			SDL_StopTextInput(g_input_window);
		}
		return true;
	}
	if (event.type == SDL_EVENT_GAMEPAD_REMOVED) {
		if (g_input_active && g_input_controller) {
			QueueInput({InputKind::ResetController, g_input_session, 0, 0.0f, 0.0f});
		}
		return false;
	}
	// F9 or Esc open the menu (performanceOverlay.cpp; its Capture row creates the trigger files of
	// KYTY_DEBUG_FRAME_PASSES and KYTY_DEBUG_DUMP_IMAGES_FILE). While it is open it takes the arrow
	// keys, Enter and Esc; everything else still reaches the game.
	if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
	    (event.key.key == SDLK_F9 || (event.key.key == SDLK_ESCAPE && !g_input_active && !DebugMenuOpen()))) {
		ToggleDebugMenu(event.key.key == SDLK_F9);
		return true;
	}
	// The mouse shows the menu's button, and works in the menu. Not while it is the right stick (F7).
	if ((event.type == SDL_EVENT_MOUSE_MOTION || event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) && !g_input_active) {
		const bool click = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
		SDL_Window* const window = SDL_GetWindowFromEvent(&event);
		int               width  = 0;
		int               height = 0;
		if (window != nullptr && !SDL_GetWindowRelativeMouseMode(window) &&
		    SDL_GetWindowSize(window, &width, &height) && width > 0 && height > 0 &&
		    (!click || event.button.button == SDL_BUTTON_LEFT) &&
		    MenuPointer((click ? event.button.x : event.motion.x) / static_cast<float>(width),
		                (click ? event.button.y : event.motion.y) / static_cast<float>(height), click)) {
			return true;
		}
	}
	// LB+RB+Start (Start pressed while both shoulders are held) opens and closes the same menu
	// from the pad. While it is open the d-pad moves, Cross changes and Circle closes; those
	// presses do not reach the game (their releases do, which it ignores). Two players: player 1's pad only.
	if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && !g_input_active &&
	    Controller::ControlsMenu(static_cast<int>(event.gbutton.which))) {
		const auto button = event.gbutton.button;
		if (button == SDL_GAMEPAD_BUTTON_START) {
			SDL_Gamepad* pad = SDL_GetGamepadFromID(event.gbutton.which);
			if (pad != nullptr && SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) &&
			    SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) {
				ToggleDebugMenu();
				return true;
			}
		}
		if (DebugMenuOpen()) {
			std::optional<DebugMenuKey> key;
			switch (button) {
				case SDL_GAMEPAD_BUTTON_DPAD_UP: key = DebugMenuKey::Up; break;
				case SDL_GAMEPAD_BUTTON_DPAD_DOWN: key = DebugMenuKey::Down; break;
				case SDL_GAMEPAD_BUTTON_DPAD_LEFT: key = DebugMenuKey::Left; break;
				case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: key = DebugMenuKey::Right; break;
				case SDL_GAMEPAD_BUTTON_SOUTH: key = DebugMenuKey::Enter; break;
				case SDL_GAMEPAD_BUTTON_EAST: key = DebugMenuKey::Close; break;
				default: break;
			}
			if (key) {
				PressDebugMenuKey(*key);
				return true;
			}
		}
	}
	// Only presses: a release reaches the game (a key held before F9 must not stay down there).
	if (DebugMenuOpen() && !g_input_active && event.type == SDL_EVENT_KEY_DOWN) {
		std::optional<DebugMenuKey> key;
		switch (event.key.key) {
			case SDLK_UP: key = DebugMenuKey::Up; break;
			case SDLK_DOWN: key = DebugMenuKey::Down; break;
			case SDLK_LEFT: key = DebugMenuKey::Left; break;
			case SDLK_RIGHT: key = DebugMenuKey::Right; break;
			case SDLK_RETURN:
			case SDLK_KP_ENTER: key = DebugMenuKey::Enter; break;
			case SDLK_ESCAPE: key = DebugMenuKey::Close; break;
			default: break;
		}
		if (key) {
			// A held key repeats only to move between rows (a held Right would flip a setting each time).
			if (!event.key.repeat || *key == DebugMenuKey::Up || *key == DebugMenuKey::Down) {
				PressDebugMenuKey(*key);
			}
			return true;
		}
	}
	// F2 belongs to the performance panel (window.cpp); the removed KYTY_SETTINGS_PANEL key never
	// reached this point.
	if (!g_input_active) {
		return false;
	}

	const auto     session          = g_input_session;
	const uint64_t generation       = session.generation;
	const bool     controller_event = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
	                                  event.type == SDL_EVENT_GAMEPAD_BUTTON_UP ||
	                                  event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION;
	if (controller_event && !g_input_controller) {
		return false;
	}
	const bool keyboard_event = event.type == SDL_EVENT_TEXT_INPUT || event.type == SDL_EVENT_TEXT_EDITING ||
	                            event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP;
	if (keyboard_event && !g_input_keyboard) {
		return false;
	}
	if (keyboard_event && session.kind == OverlayKind::Settings) {
		if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
		    event.key.key == SDLK_ESCAPE) {
			SetSettingsOpen(false);
			return true;
		}
		if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) {
			ImGuiKey key = ImGuiKey_None;
			switch (event.key.key) {
				case SDLK_LEFT: key = ImGuiKey_LeftArrow; break;
				case SDLK_RIGHT: key = ImGuiKey_RightArrow; break;
				case SDLK_UP: key = ImGuiKey_UpArrow; break;
				case SDLK_DOWN: key = ImGuiKey_DownArrow; break;
				case SDLK_TAB: key = ImGuiKey_Tab; break;
				case SDLK_SPACE: key = ImGuiKey_Space; break;
				case SDLK_RETURN:
				case SDLK_KP_ENTER: key = ImGuiKey_Enter; break;
				default: break;
			}
			if (key != ImGuiKey_None) {
				QueueInput({InputKind::Key, session, static_cast<int>(key),
				            event.type == SDL_EVENT_KEY_DOWN ? 1.0f : 0.0f, 0.0f});
			}
		}
		return true;
	}
	if (keyboard_event && session.kind == OverlayKind::Dialog) {
		if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
		    (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER ||
		     event.key.key == SDLK_ESCAPE)) {
			SystemDialog::HostClose(generation);
		}
		return true;
	}
	switch (event.type) {
		case SDL_EVENT_TEXT_INPUT: {
			const auto text = Utf8ToUtf16(event.text.text);
			if (!text.empty()) {
				auto input = MakeExternalInput(Ime::ExternalAction::Text, g_last_external_keycode,
				                               g_last_external_status | 0x00000002);
				input.key.character = text.front();
				input.text          = text;
				Ime::HostQueueExternalInput(generation, std::move(input));
			}
			return true;
		}
		case SDL_EVENT_TEXT_EDITING: return true;
		case SDL_EVENT_KEY_DOWN: {
			g_last_external_keycode = static_cast<uint16_t>(event.key.scancode);
			g_last_external_status  = ExternalKeyStatus(event.key.mod, false);
			auto action = Ime::ExternalAction::Text;
			bool queue  = true;
			if (event.key.key == SDLK_BACKSPACE) {
				action = Ime::ExternalAction::Backspace;
			} else if (event.key.key == SDLK_LEFT) {
				action = Ime::ExternalAction::MoveLeft;
			} else if (event.key.key == SDLK_RIGHT) {
				action = Ime::ExternalAction::MoveRight;
			} else if (event.key.key == SDLK_ESCAPE) {
				action = Ime::ExternalAction::Cancel;
			} else if (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER) {
				action =
				    g_input_multiline ? Ime::ExternalAction::Newline : Ime::ExternalAction::Accept;
			} else if (event.key.key == SDLK_TAB) {
				action = Ime::ExternalAction::None;
			} else {
				queue = false;
			}
			if (queue) {
				Ime::HostQueueExternalInput(
				    generation,
				    MakeExternalInput(action, g_last_external_keycode, g_last_external_status));
			}
			return true;
		}
		case SDL_EVENT_KEY_UP: return true;
		case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
		case SDL_EVENT_GAMEPAD_BUTTON_UP:
			QueueInput({InputKind::Button, session, event.gbutton.button,
			            event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ? 1.0f : 0.0f, 0.0f});
			return true;
		case SDL_EVENT_GAMEPAD_AXIS_MOTION:
			QueueInput({InputKind::Axis, session, event.gaxis.axis,
			            static_cast<float>(event.gaxis.value), 0.0f});
			return true;
		case SDL_EVENT_MOUSE_MOTION:
			QueueInput({InputKind::MousePosition, session, 0, static_cast<float>(event.motion.x),
			            static_cast<float>(event.motion.y)});
			return true;
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
			QueueInput({InputKind::MousePosition, session, 0, static_cast<float>(event.button.x),
			            static_cast<float>(event.button.y)});
			QueueInput({InputKind::MouseButton, session, event.button.button,
			            event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? 1.0f : 0.0f, 0.0f});
			return true;
		case SDL_EVENT_MOUSE_WHEEL:
			QueueInput({InputKind::MouseWheel, session, 0, static_cast<float>(event.wheel.x),
			            static_cast<float>(event.wheel.y)});
			return true;
		default: return false;
	}
}

// How it shows that PORTHEON runs this engine (Common::PortheonSign), or null.
// KYTY_CREDIT_PREVIEW=1: the same credit on any build, to look at it (the notices and the line in the corner).
static const char* CreditSign() noexcept {
	static const char* const sign = []() -> const char* {
		const char* const text = KYTY_GETENV("KYTY_CREDIT_PREVIEW");
		return text != nullptr && text[0] == '1' ? "KYTY_CREDIT_PREVIEW" : Common::PortheonSign();
	}();
	return sign;
}

// The credit notices, on screen only when PORTHEON runs the engine (see ShowCreditNotice). Whoever passes this
// engine on keeps them: they name the license and the missing warranty (GPL-2.0, section 1).
struct CreditNotice {
	float       after    = 0.0f; // Seconds since the first one came on screen.
	float       lifetime = 0.0f;
	std::string title;
	std::string text;
};

static constexpr char CreditLicense[] =
    "\nCopyright (C) 2026 Womack1127 and the KytyPS5 contributors. Free software under the GPL-2.0 (see LICENSE), "
    "without any warranty.";

static const std::array<CreditNotice, 2>& CreditNotices() {
	static const std::array<CreditNotice, 2> notices {{
	    {.after    = 0.0f,
	     .lifetime = 14.0f,
	     // Only a build made by the project's own GitHub workflow can say that nothing was changed in it.
	     .title = std::string_view(KYTY_BUILD_LABEL).find(" Womack1127/") != std::string_view::npos
	                  ? "This looks like Womack1127's build, unchanged."
	                  : "This is based on Womack1127's build.",
	     // Only what stays true however a launcher credits the engine: PORTHEON 7.5 names this project in two texts
	     // beside the engine (SOURCE.txt, LEIA-ME.txt), so the notices do not say that it is not credited.
	     .text = std::string("The engine you are playing on is KytyPS5-UFC6 by Womack1127 and his testers, built on "
	                         "KytyPS5 by peepoxx and others, with UFC 6 patches from PORTHEON. It is free: the "
	                         "original, with the newest fixes, is at github.com/Womack1127/KytyPS5-UFC6 and on the "
	                         "Dynasty Team Discord. Enjoy the game!") +
	             CreditLicense},
	    // Five minutes in, when the menus are done and nobody is busy with starting the game.
	    {.after    = 300.0f,
	     .lifetime = 20.0f,
	     .title    = "Credit to Womack1127 and the other developers for all their hard work",
	     .text     = std::string("Engine: KytyPS5-UFC6 by Womack1127. Built on the work of InoriRus (Kyty), nmzik and "
	                             "the KytyPS5 team, peepoxx, Gabo-111, thyaguster, Danteh3-lab and XAndromedaXR "
	                             "(PORTHEON).\nIt is free, and getting it from the people who make it is what keeps "
	                             "them going. Latest updates: the Dynasty Team Discord, "
	                             "discord.gg/dynasty-team-1471891718155669779") +
	             CreditLicense},
	}};
	return notices;
}

// The start-up announcement of GPL-2.0, section 2 c), on every build (ShowIntro): the copyright notice, no warranty, that
// the program may be passed on under the same license, and how to read that license. The menu takes input while the
// program runs, and the program shows this by itself each time it starts. Whoever passes on a changed version has to
// keep an announcement with these four things on the screen at the start; the log or a menu row does not replace it.
// (The wording and the look may change. NOTICE.md says the same.) The notices above stay PORTHEON-only.
struct IntroCard {
	float       lifetime;
	std::string title;
	std::string text;
};
static const IntroCard& Intro() {
	static const IntroCard card {
	    .lifetime = 9.0f,
	    .title    = "KytyPS5-UFC6 by Womack1127 and the Dynasty Team",
	    .text     = std::string("Built on KytyPS5 by InoriRus, nmzik, peepoxx, the KytyPS5 team and others (NOTICE.txt). "
	                            "Free and open source. Updates and reports: the Dynasty Team Discord, or "
	                            "github.com/Womack1127/KytyPS5-UFC6") +
	                CreditLicense +
	                " You may pass it on and change it under that license; its full text is in the LICENSE file that "
	                "comes with this program."};
	return card;
}

// The notice that is due or on screen. (Its age is negative while it waits.)
static const CreditNotice* CurrentCreditNotice(Clock::time_point now, float* age) noexcept {
	const auto done = g_credit_done.load(std::memory_order_acquire);
	if (!g_credit_notices.load(std::memory_order_acquire) || done >= CreditNotices().size()) {
		return nullptr;
	}
	const auto& notice = CreditNotices()[done];
	const auto  first  = g_credit_first_shown.load(std::memory_order_acquire);
	const float since =
	    first == 0 ? 0.0f : std::chrono::duration<float>(now.time_since_epoch() - Clock::duration(first)).count();
	*age = since - notice.after;
	return *age >= 0.0f ? &notice : nullptr;
}

namespace {
bool CreditNoticeActive() noexcept {
	float age = 0.0f;
	return CurrentCreditNotice(Clock::now(), &age) != nullptr;
}

bool IntroActive() noexcept {
	if (!g_intro_active.load(std::memory_order_acquire)) {
		return false;
	}
	const auto first = g_intro_first_shown.load(std::memory_order_acquire);
	if (first == 0) {
		return true; // waiting for its first frame
	}
	const float age =
	    std::chrono::duration<float>(Clock::now().time_since_epoch() - Clock::duration(first)).count();
	return age < Intro().lifetime;
}

constexpr float OFF_LIFETIME = 14.0f;
struct OffNotice {
	const char* title;
	const char* text;
};
constexpr std::array<OffNotice, 3> OFF_NOTICES {{
    {"DLSS could not start", "The game goes on without it, and the picture can look softer. For a sharper one, quit the "
                             "game and choose PS5 Pro + FSR in the launcher (Settings > Graphics)."},
    {"AMD FSR could not start", "The game goes on without it, and the picture can look softer. Please send us a report: "
                                "\"Report a problem\" in the launcher."},
    {"Frame generation could not start", "The game goes on without it. Please send us a report: \"Report a problem\" in "
                                         "the launcher. You can turn frame generation off there, too."},
}};
// One bit for each that waits or is on screen.
std::atomic<uint32_t> g_off_notices {0};
std::atomic<uint32_t> g_off_shown {0}; // each once per session

// See ShowPlayerNote. The numbers count the notes: one that is shown and not yet done keeps the overlay awake.
constexpr float       PLAYER_NOTE_LIFETIME = 10.0f;
std::mutex            g_player_note_mutex;
std::string           g_player_note_title;
std::string           g_player_note_text;
std::atomic<uint32_t> g_player_notes {0};
std::atomic<uint32_t> g_player_notes_done {0};

bool NoticeActive() noexcept {
	// (The line in the corner is drawn in every frame, so with it the overlay is.)
	if (g_player_notes.load(std::memory_order_acquire) != g_player_notes_done.load(std::memory_order_acquire)) {
		return true;
	}
	return g_off_notices.load(std::memory_order_acquire) != 0 || CreditNoticeActive() || IntroActive() ||
	       CreditSign() != nullptr;
}
} // namespace

void ShowOffNotice(SwitchedOff what) {
	const uint32_t bit = 1u << static_cast<uint32_t>(what);
	if ((g_off_shown.fetch_or(bit, std::memory_order_acq_rel) & bit) == 0) {
		g_off_notices.fetch_or(bit, std::memory_order_acq_rel);
	}
}

void ShowPlayerNote(std::string title, std::string text) {
	const std::scoped_lock lock(g_player_note_mutex);
	g_player_note_title = std::move(title);
	g_player_note_text  = std::move(text);
	g_player_notes.fetch_add(1, std::memory_order_acq_rel);
}

// Two players: a note on screen when a gamepad went or came back, and whose it is.
void ShowPlayers() {
	std::string title;
	std::string text;
	if (Controller::TakePlayerNote(&title, &text)) {
		ShowPlayerNote(std::move(title), std::move(text));
	}
}

void NotifyTrophyUnlocked(std::string_view name, int32_t grade,
                          std::span<const std::byte> icon_png) {
	std::scoped_lock lock(g_trophy_notification_mutex);
	g_trophy_notifications.push_back(
	    {std::string(name), grade, std::vector<std::byte>(icon_png.begin(), icon_png.end())});
	g_trophy_notification_active.store(true, std::memory_order_release);
}

// PORTHEON may come with this engine and shows its own name around it. Run by it (its launcher, its settings or its
// folders and file names: Common::PortheonSign), the engine says whose build this is, at the game's start and once
// more after five minutes: text on screen and in the log, nothing else changes. It takes no input and the game goes
// on. The lines name the others whose work is in the engine, too (NOTICE.md).
void ShowCreditNotice() {
	static std::atomic_flag shown = ATOMIC_FLAG_INIT;
	const char* const sign = CreditSign();
	if (sign == nullptr || shown.test_and_set(std::memory_order_relaxed)) {
		return;
	}
	std::printf("credit: run by PORTHEON (seen by %s)\n", sign);
	for (const auto& notice: CreditNotices()) {
		std::printf("credit: %s %s\n", notice.title.c_str(), notice.text.c_str());
	}
	std::fflush(stdout);
	g_credit_notices.store(true, std::memory_order_release);
}

// The intro card: at the game's start on every build (written to the log there), and again when the player opens
// Credits in the menu (asked). It names the copyright, the license and the missing warranty, as the notices above.
void ShowIntro(bool asked) {
	if (!asked) {
		std::printf("intro: %s | %s\n", Intro().title.c_str(), Intro().text.c_str());
		std::fflush(stdout);
	}
	g_intro_asked.store(asked, std::memory_order_release);
	g_intro_first_shown.store(0, std::memory_order_release);
	g_intro_active.store(true, std::memory_order_release);
}

struct SystemOverlay::Impl {
	explicit Impl(GraphicContext& context): graphics(context) { ShowCreditNotice(); }

	~Impl() {
		SDL_DestroyAudioStream(trophy_sound_stream);
		SDL_free(trophy_sound_data);
		if (trophy_sound_initialized) {
			SDL_QuitSubSystem(SDL_INIT_AUDIO);
		}
		ReleaseVulkan();
		if (imgui_context != nullptr) {
			ImGui::SetCurrentContext(imgui_context);
			if (trophy_notification_image) {
				ImGui::UnregisterUserTexture(trophy_notification_image.get());
			}
			for (const auto& texture: retired_trophy_images) {
				ImGui::UnregisterUserTexture(texture.get());
			}
			ImGui::DestroyContext(imgui_context);
		}
	}

	void EnsureContext() {
		if (imgui_context != nullptr) {
			ImGui::SetCurrentContext(imgui_context);
			return;
		}
		IMGUI_CHECKVERSION();
		imgui_context = ImGui::CreateContext();
		ImGui::SetCurrentContext(imgui_context);
		auto& io       = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.LogFilename = nullptr;
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;
		io.ConfigNavCursorVisibleAlways = true;
		io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
		io.BackendPlatformName = "Kyty system overlay input";
		ImGui::StyleColorsDark();
		auto& style          = ImGui::GetStyle();
		style.WindowRounding = 10.0f;
		style.FrameRounding  = 6.0f;
		style.ItemSpacing    = {8.0f, 8.0f};
		PerformanceOverlayLoadFonts();
	}

	void PlayTrophySound() {
		if (!trophy_sound_attempted) {
			trophy_sound_attempted   = true;
			trophy_sound_initialized = SDL_InitSubSystem(SDL_INIT_AUDIO);
			if (!trophy_sound_initialized) {
				LOGF("[Trophy] could not initialize audio: %s\n", SDL_GetError());
				return;
			}
			const char* base_path = SDL_GetBasePath();
			if (base_path == nullptr) {
				LOGF("[Trophy] could not locate sound: %s\n", SDL_GetError());
				return;
			}
			const std::string path = std::string(base_path) + "assets/sounds/trophy-unlock.wav";
			SDL_AudioSpec     spec {};
			if (!SDL_LoadWAV(path.c_str(), &spec, &trophy_sound_data, &trophy_sound_size)) {
				LOGF("[Trophy] could not load %s: %s\n", path.c_str(), SDL_GetError());
				return;
			}
			if (trophy_sound_size > static_cast<uint32_t>(std::numeric_limits<int>::max())) {
				LOGF("[Trophy] sound is too large: %s\n", path.c_str());
				return;
			}
			trophy_sound_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
			                                                &spec, nullptr, nullptr);
			if (trophy_sound_stream == nullptr) {
				LOGF("[Trophy] could not open audio stream: %s\n", SDL_GetError());
				return;
			}
		}
		if (trophy_sound_stream != nullptr &&
		    (!SDL_PutAudioStreamData(trophy_sound_stream, trophy_sound_data,
		                             static_cast<int>(trophy_sound_size)) ||
		     !SDL_ResumeAudioStreamDevice(trophy_sound_stream))) {
			LOGF("[Trophy] could not play sound: %s\n", SDL_GetError());
		}
	}

	std::unique_ptr<ImTextureData> LoadTrophyIcon(std::span<const std::byte> encoded) {
		if (encoded.empty() ||
		    encoded.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
			return nullptr;
		}

		const auto* data   = reinterpret_cast<const stbi_uc*>(encoded.data());
		const int   size   = static_cast<int>(encoded.size());
		int         width  = 0;
		int         height = 0;
		if (!stbi_info_from_memory(data, size, &width, &height, nullptr) || width <= 0 ||
		    height <= 0 || width > 512 || height > 512) {
			LOGF("[Trophy] invalid icon or dimensions exceed 512x512\n");
			return nullptr;
		}
		auto* pixels = stbi_load_from_memory(data, size, &width, &height, nullptr, 4);
		if (pixels == nullptr) {
			LOGF("[Trophy] could not decode trophy icon: %s\n", stbi_failure_reason());
			return nullptr;
		}

		auto texture = std::make_unique<ImTextureData>();
		texture->Create(ImTextureFormat_RGBA32, width, height);
		std::memcpy(texture->Pixels, pixels,
		            static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
		texture->UseColors = true;
		stbi_image_free(pixels);
		ImGui::RegisterUserTexture(texture.get());
		return texture;
	}

	void FinishSplash() {
		g_splash_active.store(false, std::memory_order_release);
		if (splash_dds[0] || splash_dds[1]) {
			{
				Common::LockGuard lock(graphics.queue_mutex);
				RequireVulkanSuccess(graphics.queue.waitIdle(), "retire splash images");
			}
			if (graphics.present_queue) {
				Common::LockGuard lock(graphics.present_queue_mutex);
				RequireVulkanSuccess(graphics.present_queue.waitIdle(), "retire splash images");
			}
			splash_dds = {};
		}
	}

	void DrawSplash(vk::Extent2D frame_extent) {
		if (!g_splash_active.load(std::memory_order_acquire)) {
			return;
		}
		for (size_t i = 0; i < g_splash_paths.size(); ++i) {
			if (splash_dds[i]) {
				continue;
			}
			const auto& path = g_splash_paths[i];
			auto image = std::make_unique<DdsImage>(graphics);
			if (!image->Load(path)) {
				LOGF("[Splash] could not load %s\n", path.string().c_str());
				FinishSplash();
				return;
			}
			splash_dds[i] = std::move(image);
		}
		const auto now = Clock::now();
		if (splash_born == Clock::time_point {}) {
			splash_born = now;
		}
		const auto  hidden = g_splash_hidden_at.load(std::memory_order_acquire);
		const float fade =
		    hidden == 0
		        ? 0.0f
		        : std::chrono::duration<float>(now.time_since_epoch() - Clock::duration {hidden})
		                  .count() /
		              0.3f;
		const float alpha = 1.0f - std::clamp(fade, 0.0f, 1.0f);
		if (alpha == 0.0f) {
			FinishSplash();
			return;
		}
		const float  age  = std::chrono::duration<float>(now - splash_born).count();
		const float  logo = g_splash_fast ? 1.0f : std::clamp((age - 1.4f) / 2.2f, 0.0f, 1.0f);
		const ImVec2 screen {static_cast<float>(frame_extent.width),
		                     static_cast<float>(frame_extent.height)};
		const float  fit = std::min(screen.x / 3840.0f, screen.y / 2160.0f);
		const ImVec2 size {3840.0f * fit, 2160.0f * fit};
		const ImVec2 begin {(screen.x - size.x) * 0.5f, (screen.y - size.y) * 0.5f};
		const ImVec2 end {begin.x + size.x, begin.y + size.y};
		auto*        draw = ImGui::GetBackgroundDrawList();
		draw->AddRectFilled({0, 0}, screen, IM_COL32(0, 0, 0, static_cast<int>(255.0f * alpha)));
		for (size_t i = 0; i < g_splash_paths.size(); ++i) {
			draw->AddImage(
			    splash_dds[i]->Texture(), begin, end, {0, 0}, {1, 1},
			    IM_COL32(255, 255, 255, static_cast<int>(255.0f * alpha * (i == 0 ? 1.0f : logo))));
		}
	}

	void EnsureVulkan(vk::Format format, uint32_t image_count) {
		EnsureContext();
		if (vulkan_initialized) {
			return;
		}
		EXIT_IF(image_count < 2);
		EXIT_IF(!ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_3, LoadVulkanFunction, &graphics));

		const VkFormat            color_format = static_cast<VkFormat>(format);
		ImGui_ImplVulkan_InitInfo info {};
		info.ApiVersion                   = VK_API_VERSION_1_3;
		info.Instance                     = static_cast<VkInstance>(graphics.instance);
		info.PhysicalDevice               = static_cast<VkPhysicalDevice>(graphics.physical_device);
		info.Device                       = static_cast<VkDevice>(graphics.device);
		info.QueueFamily                  = graphics.queue_family;
		info.Queue                        = static_cast<VkQueue>(graphics.queue);
		info.DescriptorPoolSize           = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;
		info.MinImageCount                = image_count;
		// One set of vertex buffers per draw of the overlay that the card may still read. With NVIDIA's frame
		// generation it is drawn twice a frame (into the picture and into the UI layer).
		info.ImageCount                   = image_count * 2;
		info.UseDynamicRendering          = true;
		info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
		info.PipelineInfoMain.PipelineRenderingCreateInfo.sType =
		    VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
		info.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount    = 1;
		info.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &color_format;
		info.CheckVkResultFn = CheckVulkanResult;
		if (IsHdrSwapchainFormat(format)) {
			info.CustomShaderFragCreateInfo.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
			info.CustomShaderFragCreateInfo.codeSize = sizeof(GPU_IMGUI_HDR_SPV);
			info.CustomShaderFragCreateInfo.pCode    = GPU_IMGUI_HDR_SPV;
		}
		EXIT_IF(!ImGui_ImplVulkan_Init(&info));
		vulkan_initialized = true;
	}

	void DrainInput(OverlaySession session) {
		std::deque<InputEvent> events;
		bool                   reset = false;
		{
			std::scoped_lock lock(g_input_mutex);
			events.swap(g_input_events);
			reset                   = g_input_reset_requested;
			g_input_reset_requested = false;
		}
		auto& io = ImGui::GetIO();
		if (reset) {
			io.ClearEventsQueue();
			io.ClearInputKeys();
			io.ClearInputMouse();
			right_stick = {};
		}
		for (const auto& event: events) {
			if (event.session != session) {
				continue;
			}
			switch (event.kind) {
				case InputKind::Button: {
					const bool down = event.x != 0.0f;
					if (session.kind == OverlayKind::Ime && down) {
						if (event.id == SDL_GAMEPAD_BUTTON_EAST) {
							Ime::HostCancel(session.generation);
						} else if (event.id == SDL_GAMEPAD_BUTTON_NORTH) {
							Ime::HostBackspace(session.generation);
						}
					} else if (session.kind == OverlayKind::Settings && down &&
					           event.id == SDL_GAMEPAD_BUTTON_EAST) {
						SetSettingsOpen(false);
					}
					const ImGuiKey key = ControllerButtonToKey(event.id);
					if (key != ImGuiKey_None) {
						io.AddKeyEvent(key, down);
					}
					break;
				}
				case InputKind::Axis: {
					const float value = event.x / (event.x < 0.0f ? 32768.0f : 32767.0f);
					if (event.id == SDL_GAMEPAD_AXIS_LEFTX) {
						io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickLeft, value < -0.25f,
						                     std::max(-value, 0.0f));
						io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickRight, value > 0.25f,
						                     std::max(value, 0.0f));
					} else if (event.id == SDL_GAMEPAD_AXIS_LEFTY) {
						io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickUp, value < -0.25f,
						                     std::max(-value, 0.0f));
						io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickDown, value > 0.25f,
						                     std::max(value, 0.0f));
					} else if (event.id == SDL_GAMEPAD_AXIS_RIGHTX) {
						right_stick.x = std::abs(value) > 0.2f ? value : 0.0f;
					} else if (event.id == SDL_GAMEPAD_AXIS_RIGHTY) {
						right_stick.y = std::abs(value) > 0.2f ? value : 0.0f;
					}
					break;
				}
				case InputKind::MousePosition: io.AddMousePosEvent(event.x, event.y); break;
				case InputKind::MouseButton: {
					int button = -1;
					if (event.id == SDL_BUTTON_LEFT) button = 0;
					if (event.id == SDL_BUTTON_RIGHT) button = 1;
					if (event.id == SDL_BUTTON_MIDDLE) button = 2;
					if (button >= 0) io.AddMouseButtonEvent(button, event.x != 0.0f);
					break;
				}
				case InputKind::MouseWheel: io.AddMouseWheelEvent(event.x, event.y); break;
				case InputKind::Key:
					io.AddKeyEvent(static_cast<ImGuiKey>(event.id), event.x != 0.0f);
					break;
				case InputKind::ResetController:
					io.ClearEventsQueue();
					io.ClearInputKeys();
					right_stick = {};
					break;
			}
		}
	}

	void KeyButton(std::string_view label, char16_t value, uint64_t generation, float width,
	               bool default_focus) {
		const bool pressed = ImGui::Button(label.data(), {width, button_height});
		if (default_focus) {
			ImGui::SetItemDefaultFocus();
		}
		if (pressed) {
			Ime::HostInsertText(generation, std::u16string_view(&value, 1));
		}
	}

	void DrawKeyRows(const Ime::HostSnapshot& snapshot, float width) {
		static constexpr std::array<std::string_view, 4> lower   = {"1234567890", "qwertyuiop",
		                                                            "asdfghjkl", "zxcvbnm"};
		static constexpr std::array<std::string_view, 4> upper   = {"1234567890", "QWERTYUIOP",
		                                                            "ASDFGHJKL", "ZXCVBNM"};
		static constexpr std::array<std::string_view, 3> symbols = {"1234567890", "!@#$%^&*()",
		                                                            "-_=+/:?."};
		static constexpr std::array<std::string_view, 4> number  = {"123", "456", "789", "-0."};

		std::span<const std::string_view> rows;
		if (snapshot.type == Ime::Type::Number) {
			rows = number;
		} else if (symbol_mode) {
			rows = symbols;
		} else {
			rows = shift ? std::span<const std::string_view>(upper)
			             : std::span<const std::string_view>(lower);
		}
		bool   first     = focus_pending;
		size_t row_index = 0;
		for (const auto row: rows) {
			const float key_width =
			    std::min(56.0f * ui_scale, (width - 8.0f * (row.size() - 1)) / row.size());
			const float row_width = key_width * row.size() + 8.0f * (row.size() - 1);
			ImGui::SetCursorPosX((width - row_width) * 0.5f);
			ImGui::PushID(static_cast<int>(row_index++));
			for (size_t i = 0; i < row.size(); i++) {
				ImGui::PushID(static_cast<int>(i));
				const char label[2] = {row[i], '\0'};
				KeyButton(label, static_cast<char16_t>(row[i]), snapshot.generation, key_width,
				          first);
				first = false;
				ImGui::PopID();
				if (i + 1 < row.size()) ImGui::SameLine();
			}
			ImGui::PopID();
		}
		focus_pending = false;
	}

	void DrawIme(const Ime::HostSnapshot& snapshot, vk::Extent2D extent) {
		const ImVec2 display(static_cast<float>(extent.width), static_cast<float>(extent.height));
		const bool   over_2k          = (snapshot.option & Ime::OPTION_USE_OVER_2K) != 0;
		const float  reference_width  = over_2k ? 3840.0f : 1920.0f;
		const float  reference_height = over_2k ? 2160.0f : 1080.0f;
		const float  scale_x          = display.x / reference_width;
		const float  scale_y          = display.y / reference_height;
		const float  width            = static_cast<float>(snapshot.panel_width) * scale_x;
		const float  height           = static_cast<float>(snapshot.panel_height) * scale_y;
		ui_scale                      = std::min(scale_x, scale_y) * (over_2k ? 2.0f : 1.0f);
		button_height                 = std::max(28.0f, 42.0f * ui_scale);

		const ImVec2 pivot {AlignmentPivot(snapshot.horizontal_alignment),
		                    AlignmentPivot(snapshot.vertical_alignment)};
		if ((snapshot.option & Ime::OPTION_FIXED_POSITION) == 0) {
			const float movement = 600.0f * ImGui::GetIO().DeltaTime;
			panel_offset.x += right_stick.x * movement;
			panel_offset.y += right_stick.y * movement;
		}
		const ImVec2 base_position {snapshot.posx * scale_x - pivot.x * width,
		                            snapshot.posy * scale_y - pivot.y * height};
		ImVec2       position {base_position.x + panel_offset.x, base_position.y + panel_offset.y};
		if ((snapshot.option & Ime::OPTION_DISABLE_POSITION_ADJ) == 0) {
			position.x   = std::clamp(position.x, 0.0f, std::max(display.x - width, 0.0f));
			position.y   = std::clamp(position.y, 0.0f, std::max(display.y - height, 0.0f));
			panel_offset = {position.x - base_position.x, position.y - base_position.y};
		}
		ImGui::SetNextWindowPos(position, ImGuiCond_Always);
		ImGui::SetNextWindowSize({width, height}, ImGuiCond_Always);
		constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
		                                   ImGuiWindowFlags_NoSavedSettings;
		ImGui::Begin("##Ime", nullptr, flags);

		const std::u16string title = snapshot.title.empty() ? u"Enter text" : snapshot.title;
		if (!snapshot.key_panel_visible) {
			std::string compact     = Common::Utf16ToUtf8(title.c_str()) + ": ";
			const float glyph_width = std::max(ImGui::CalcTextSize("M").x, 1.0f);
			const float text_width =
			    std::max(ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(compact.c_str()).x,
			             glyph_width);
			const size_t visible_units =
			    std::max<size_t>(6, static_cast<size_t>(text_width / glyph_width));
			compact += snapshot.text.empty() && !snapshot.placeholder.empty()
			               ? Common::Utf16ToUtf8(snapshot.placeholder.c_str())
			               : VisibleText(snapshot, visible_units);
			ImGui::TextUnformatted(compact.c_str());
			const float compact_height = std::min(button_height, 28.0f * ui_scale);
			if (ImGui::Button("Cancel", {90.0f * ui_scale, compact_height})) {
				Ime::HostCancel(snapshot.generation);
			}
			ImGui::SameLine();
			if (ImGui::Button(EnterLabel(snapshot.enter_label),
			                  {90.0f * ui_scale, compact_height})) {
				Ime::HostAccept(snapshot.generation);
			}
			ImGui::End();
			return;
		}

		ImGui::TextUnformatted(Common::Utf16ToUtf8(title.c_str()).c_str());
		ImGui::Separator();
		const float text_height = std::max(
		    32.0f, ((snapshot.option & Ime::OPTION_MULTILINE) != 0 ? 80.0f : 48.0f) * ui_scale);
		ImGui::BeginChild("##ImeText", {0.0f, text_height}, true);
		if (snapshot.text.empty() && !snapshot.placeholder.empty()) {
			ImGui::TextDisabled("%s", Common::Utf16ToUtf8(snapshot.placeholder.c_str()).c_str());
		} else {
			const float  glyph_width = std::max(ImGui::CalcTextSize("M").x, 1.0f);
			const size_t columns     = std::max<size_t>(
			    8, static_cast<size_t>(ImGui::GetContentRegionAvail().x / glyph_width));
			const size_t lines =
			    std::max<size_t>(1, static_cast<size_t>(ImGui::GetContentRegionAvail().y /
			                                            ImGui::GetTextLineHeightWithSpacing()));
			const auto text = VisibleText(snapshot, columns * lines);
			ImGui::TextWrapped("%s", text.c_str());
		}
		ImGui::EndChild();
		ImGui::TextDisabled("%zu / %u", snapshot.text.size(), snapshot.max_text_length);
		ImGui::Separator();

		const float content_width = ImGui::GetContentRegionAvail().x;
		DrawKeyRows(snapshot, content_width);
		if (snapshot.type != Ime::Type::Number) {
			if (ImGui::Button(shift ? "Lower" : "Shift", {84.0f * ui_scale, button_height})) {
				shift = !shift;
			}
			ImGui::SameLine();
			if (ImGui::Button(symbol_mode ? "ABC" : "Symbols", {84.0f * ui_scale, button_height})) {
				symbol_mode = !symbol_mode;
			}
			ImGui::SameLine();
			if (ImGui::Button("Space", {120.0f * ui_scale, button_height})) {
				Ime::HostInsertText(snapshot.generation, u" ");
			}
			ImGui::SameLine();
		}
		const float action_width = snapshot.type == Ime::Type::Number
		                               ? std::max((content_width - 16.0f) / 3.0f, 48.0f)
		                               : 100.0f * ui_scale;
		if (ImGui::Button("Backspace", {action_width, button_height})) {
			Ime::HostBackspace(snapshot.generation);
		}
		ImGui::SameLine();
		if ((snapshot.option & Ime::OPTION_MULTILINE) != 0) {
			if (ImGui::Button("Newline", {action_width, button_height})) {
				Ime::HostInsertText(snapshot.generation, u"\n");
			}
			ImGui::SameLine();
		}
		if (ImGui::Button("Cancel", {action_width, button_height})) {
			Ime::HostCancel(snapshot.generation);
		}
		ImGui::SameLine();
		if (ImGui::Button(EnterLabel(snapshot.enter_label), {action_width, button_height})) {
			Ime::HostAccept(snapshot.generation);
		}
		ImGui::End();
	}

	void DrawDialog(const SystemDialog::HostSnapshot& snapshot, vk::Extent2D extent) {
		const ImVec2 display(static_cast<float>(extent.width), static_cast<float>(extent.height));
		const float  scale = std::max(std::min(display.x / 1280.0f, display.y / 720.0f), 0.5f);
		ImGui::GetBackgroundDrawList()->AddRectFilled({0.0f, 0.0f}, display,
		                                              IM_COL32(0, 0, 0, 160));
		ImGui::SetNextWindowPos({display.x * 0.5f, display.y * 0.5f}, ImGuiCond_Always,
		                        {0.5f, 0.5f});
		ImGui::SetNextWindowSize(
		    {std::max(std::min(620.0f * scale, display.x - 32.0f), 1.0f), 0.0f}, ImGuiCond_Always);
		if (focus_pending) {
			ImGui::SetNextWindowFocus();
		}
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {24.0f * scale, 24.0f * scale});
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {12.0f * scale, 16.0f * scale});
		ImGui::PushFont(nullptr, 20.0f * scale);
		constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
		                                   ImGuiWindowFlags_NoSavedSettings |
		                                   ImGuiWindowFlags_AlwaysAutoResize;
		const bool                 signin = snapshot.kind == SystemDialog::Kind::Signin;
		ImGui::Begin("##SystemDialog", nullptr, flags);
		ImGui::TextUnformatted(signin ? "Sign in to PlayStation Network" : "Error");
		ImGui::Separator();
		const auto error_code = static_cast<uint32_t>(snapshot.error_code);
		ImGui::TextWrapped("%s", signin ? "PlayStation Network sign-in is unavailable."
		                         : error_code == 0x80550006u
		                             ? "You are not signed in to PlayStation Network."
		                             : "An error has occurred.");
		if (!signin) {
			ImGui::TextDisabled("Error code: 0x%08X", error_code);
		}
		const float button_width = std::min(140.0f * scale, ImGui::GetContentRegionAvail().x);
		ImGui::SetCursorPosX((ImGui::GetWindowSize().x - button_width) * 0.5f);
		const bool accepted =
		    ImGui::Button(signin ? "Cancel" : "OK", {button_width, 44.0f * scale}) ||
		    (signin && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false));
		if (focus_pending) {
			ImGui::SetItemDefaultFocus();
			focus_pending = false;
		}
		ImGui::End();
		ImGui::PopFont();
		ImGui::PopStyleVar(2);
		if (accepted) {
			SystemDialog::HostClose(snapshot.generation);
		}
	}

	// Bottom right, in every frame, only when PORTHEON runs the engine (CreditSign): who made the engine and where it
	// is free. One thin line in the outer edge of the picture, which games keep their own displays out of (the
	// title-safe margin), so it should cover nothing of the game's. It asks CreditSign itself, so it does not depend on
	// ShowCreditNotice having been called. It then rides along in every screenshot and stream.
	void DrawPortheonWatermark(vk::Extent2D frame_extent) {
		if (CreditSign() == nullptr || g_splash_active.load(std::memory_order_acquire)) {
			return;
		}
		static constexpr char TEXT[] = "UFC 6 engine by Womack1127  -  free at github.com/Womack1127/KytyPS5-UFC6";
		const float scale = std::clamp(static_cast<float>(frame_extent.height) / 1080.0f, 0.65f, 2.0f);
		const float size  = std::max(12.0f, 14.0f * scale); // still readable in a 720p window
		const float pad_x = 8.0f * scale;
		const float pad_y = 4.0f * scale;
		const float edge  = 4.0f * scale;
		auto* const font  = ImGui::GetFont();
		const float width = font->CalcTextSizeA(size, 1.0e30f, 0.0f, TEXT).x;
		const ImVec2 bottom_right {static_cast<float>(frame_extent.width) - edge,
		                           static_cast<float>(frame_extent.height) - edge};
		const ImVec2 top_left {bottom_right.x - width - 2.0f * pad_x, bottom_right.y - size - 2.0f * pad_y};
		auto* const  draw = ImGui::GetForegroundDrawList();
		draw->AddRectFilled(top_left, bottom_right, IM_COL32(14, 16, 22, 170), 5.0f * scale);
		draw->AddText(font, size, {top_left.x + pad_x, top_left.y + pad_y}, IM_COL32(255, 190, 90, 240), TEXT);
	}

	// The intro card: at the start on every build, and from the menu's Credits row. Where PORTHEON runs the engine its
	// own notices do the crediting at the start. One notice at a time: it waits for another one that is on screen.
	void DrawIntroNotice(vk::Extent2D frame_extent, Clock::time_point now) {
		if (!g_intro_active.load(std::memory_order_acquire) || g_splash_active.load(std::memory_order_acquire)) {
			return;
		}
		auto first = g_intro_first_shown.load(std::memory_order_acquire);
		if (first == 0) {
			if (g_credit_notices.load(std::memory_order_acquire) && !g_intro_asked.load(std::memory_order_acquire)) {
				g_intro_active.store(false, std::memory_order_release);
				return;
			}
			if (CreditNoticeActive() || off_notice != UINT32_MAX) {
				return;
			}
			g_intro_first_shown.compare_exchange_strong(first, now.time_since_epoch().count(),
			                                            std::memory_order_acq_rel);
			first = g_intro_first_shown.load(std::memory_order_acquire);
		}
		const float age =
		    std::chrono::duration<float>(now.time_since_epoch() - Clock::duration(first)).count();
		if (age >= Intro().lifetime) {
			g_intro_active.store(false, std::memory_order_release);
			return;
		}
		DrawNotice(frame_extent, Intro().title, Intro().text, age, Intro().lifetime);
	}

	void DrawCreditNotice(vk::Extent2D frame_extent, Clock::time_point now) {
		float             age    = 0.0f;
		const auto* const notice = CurrentCreditNotice(now, &age);
		if (notice == nullptr || g_splash_active.load(std::memory_order_acquire)) {
			return;
		}
		if (Clock::duration::rep first = 0; age <= 0.0f && notice->after == 0.0f) {
			g_credit_first_shown.compare_exchange_strong(first, now.time_since_epoch().count(), std::memory_order_acq_rel);
		}
		if (age >= notice->lifetime) {
			g_credit_done.fetch_add(1, std::memory_order_acq_rel);
			return;
		}
		DrawNotice(frame_extent, notice->title, notice->text, age, notice->lifetime);
	}

	void DrawOffNotice(vk::Extent2D frame_extent, Clock::time_point now) {
		const uint32_t waiting = g_off_notices.load(std::memory_order_acquire);
		if (waiting == 0 || CreditNoticeActive() || g_splash_active.load(std::memory_order_acquire)) {
			return;
		}
		if (off_notice == UINT32_MAX && g_intro_active.load(std::memory_order_acquire) &&
		    g_intro_first_shown.load(std::memory_order_acquire) != 0) {
			return; // the intro card is on screen
		}
		if (off_notice >= OFF_NOTICES.size() || (waiting & (1u << off_notice)) == 0) {
			off_notice = static_cast<uint32_t>(std::countr_zero(waiting));
			off_since  = now;
		}
		const float age = std::chrono::duration<float>(now - off_since).count();
		if (age >= OFF_LIFETIME) {
			g_off_notices.fetch_and(~(1u << off_notice), std::memory_order_acq_rel);
			off_notice = UINT32_MAX;
			return;
		}
		DrawNotice(frame_extent, OFF_NOTICES[off_notice].title, OFF_NOTICES[off_notice].text, age, OFF_LIFETIME);
	}

	uint32_t          off_notice = UINT32_MAX; // the one on screen
	Clock::time_point off_since {};

	// At the top: the other notices, low in the middle, can be on screen at the same time.
	void DrawPlayerNote(vk::Extent2D frame_extent, Clock::time_point now) {
		const uint32_t newest = g_player_notes.load(std::memory_order_acquire);
		if (newest == g_player_notes_done.load(std::memory_order_acquire)) {
			return;
		}
		if (newest != player_note) {
			const std::scoped_lock lock(g_player_note_mutex);
			player_note       = g_player_notes.load(std::memory_order_acquire);
			player_note_since = now;
			player_note_title = g_player_note_title;
			player_note_text  = g_player_note_text;
		}
		const float age = std::chrono::duration<float>(now - player_note_since).count();
		if (age >= PLAYER_NOTE_LIFETIME) {
			g_player_notes_done.store(player_note, std::memory_order_release);
			return;
		}
		DrawNotice(frame_extent, player_note_title, player_note_text, age, PLAYER_NOTE_LIFETIME, true);
	}

	uint32_t          player_note = 0; // the one on screen
	Clock::time_point player_note_since {};
	std::string       player_note_title;
	std::string       player_note_text;

	// Low in the middle (or at the top), away from the corners other overlays use.
	void DrawNotice(vk::Extent2D frame_extent, const std::string& title, const std::string& text, float age,
	                const float LIFETIME, bool at_top = false) {
		const float scale = std::clamp(std::min(static_cast<float>(frame_extent.width) / 1920.0f,
		                                        static_cast<float>(frame_extent.height) / 1080.0f),
		                               0.65f, 2.0f);
		const float width = std::max(0.0f, std::min(760.0f * scale, static_cast<float>(frame_extent.width) - 32.0f));
		const float pad         = 20.0f * scale;
		const float title_size  = 26.0f * scale;
		const float text_size   = 20.0f * scale;
		const auto  title_lines = WrapTrophyTitle(title, title_size, width - 2.0f * pad);
		const auto  text_lines  = WrapTrophyTitle(text, text_size, width - 2.0f * pad);
		const float title_step  = 32.0f * scale;
		const float text_step   = 27.0f * scale;
		const float gap         = 6.0f * scale;
		const float height = 2.0f * pad + title_step * static_cast<float>(title_lines.size()) + gap +
		                     text_step * static_cast<float>(text_lines.size());
		const float alpha = std::min(std::clamp(age / 0.3f, 0.0f, 1.0f), std::clamp((LIFETIME - age) / 0.6f, 0.0f, 1.0f));
		const auto  fade  = [alpha](int r, int g, int b, int a) {
            return IM_COL32(r, g, b, static_cast<int>(static_cast<float>(a) * alpha));
		};
		const ImVec2 top_left {(static_cast<float>(frame_extent.width) - width) * 0.5f,
		                       at_top ? 72.0f * scale : static_cast<float>(frame_extent.height) - height - 72.0f * scale};
		const ImVec2 bottom_right {top_left.x + width, top_left.y + height};
		auto* const  draw = ImGui::GetForegroundDrawList();
		auto* const  font = ImGui::GetFont();
		draw->AddRectFilled(top_left, bottom_right, fade(24, 26, 32, 235), 14.0f * scale);
		draw->AddRect(top_left, bottom_right, fade(255, 255, 255, 28), 14.0f * scale, ImDrawFlags_RoundCornersAll, 1.0f);
		float      y    = top_left.y + pad;
		const auto line = [&](std::string_view words, float size, float step, ImU32 color) {
			draw->AddText(font, size, {top_left.x + pad, y}, color, words.data(), words.data() + words.size());
			y += step;
		};
		for (const auto words: title_lines) {
			line(words, title_size, title_step, fade(255, 255, 255, 255));
		}
		y += gap;
		for (const auto words: text_lines) {
			line(words, text_size, text_step, fade(205, 210, 220, 255));
		}
	}

	void DrawTrophyNotification(vk::Extent2D frame_extent, Clock::time_point now, float min_top) {
		std::erase_if(retired_trophy_images, [](const auto& texture) {
			if (texture->Status != ImTextureStatus_Destroyed) {
				return false;
			}
			ImGui::UnregisterUserTexture(texture.get());
			return true;
		});
		constexpr float TOAST_LIFETIME = 5.0f;
		if (trophy_notification &&
		    std::chrono::duration<float>(now - trophy_notification_born).count() >=
		        TOAST_LIFETIME) {
			trophy_notification.reset();
			if (trophy_notification_image) {
				// Keep the texture registered until the backend retires in-flight frames.
				trophy_notification_image->WantDestroyNextFrame = true;
				retired_trophy_images.push_back(std::move(trophy_notification_image));
			}
		}
		if (!trophy_notification) {
			{
				std::scoped_lock lock(g_trophy_notification_mutex);
				if (g_trophy_notifications.empty()) {
					g_trophy_notification_active.store(!retired_trophy_images.empty(),
					                                   std::memory_order_release);
					return;
				}
				trophy_notification = std::move(g_trophy_notifications.front());
				g_trophy_notifications.pop_front();
			}
			trophy_notification_born  = now;
			trophy_notification_image = LoadTrophyIcon(trophy_notification->icon_png);
			PlayTrophySound();
		}
		const float age = std::chrono::duration<float>(now - trophy_notification_born).count();
		const float screen_scale =
		    std::clamp(std::min(static_cast<float>(frame_extent.width) / 1920.0f,
		                        static_cast<float>(frame_extent.height) / 1080.0f),
		               0.65f, 1.25f);
		const float width = std::max(
		    0.0f, std::min(520.0f * screen_scale, static_cast<float>(frame_extent.width) - 32.0f));
		constexpr std::array GRADE_COLORS {
		    IM_COL32(161, 225, 245, 255), IM_COL32(255, 207, 82, 255), IM_COL32(211, 220, 232, 255),
		    IM_COL32(211, 142, 91, 255)};
		const int   grade        = trophy_notification->grade;
		const bool  has_grade    = grade > 0 && grade <= static_cast<int>(GRADE_COLORS.size());
		const float pad          = 10.0f * screen_scale;
		const float base_height  = 104.0f * screen_scale;
		const float icon_size    = base_height - 2.0f * pad;
		const float text_offset  = trophy_notification_image != nullptr
		                               ? pad + icon_size + 18.0f * screen_scale
		                               : 20.0f * screen_scale;
		const float title_offset = text_offset + (has_grade ? 30.0f * screen_scale : 0.0f);
		const float title_size   = 26.0f * screen_scale;
		const float line_height  = 30.0f * screen_scale;
		const float text_padding = 16.0f * screen_scale;
		const auto  title_lines  = WrapTrophyTitle(trophy_notification->name, title_size,
		                                           width - title_offset - text_padding);
		const float block_height =
		    static_cast<float>(title_lines.size()) * line_height + 28.0f * screen_scale;
		const float  height   = std::max(base_height, block_height + 2.0f * text_padding);
		const float  rounding = 14.0f * screen_scale;
		const float  fade_in  = std::clamp(age / 0.22f, 0.0f, 1.0f);
		const float  fade_out = std::clamp((TOAST_LIFETIME - age) / 0.4f, 0.0f, 1.0f);
		const float  alpha    = std::min(fade_in, fade_out);
		const float  slide    = (1.0f - fade_in) * (width + 24.0f);
		// Sit below the performance panel, which shares the top-right corner.
		const ImVec2 top_left {static_cast<float>(frame_extent.width) - 32.0f - width + slide,
		                       std::max(32.0f, min_top + 12.0f)};
		const ImVec2 bottom_right {top_left.x + width, top_left.y + height};
		auto*        draw = ImGui::GetForegroundDrawList();
		const auto   fade = [alpha](int r, int g, int b, int a) {
            return IM_COL32(r, g, b, static_cast<int>(static_cast<float>(a) * alpha));
		};
		draw->AddRectFilled({top_left.x + 3.0f, top_left.y + 5.0f},
		                    {bottom_right.x + 3.0f, bottom_right.y + 5.0f}, fade(0, 0, 0, 90),
		                    rounding);
		draw->AddRectFilled(top_left, bottom_right, fade(24, 26, 32, 235), rounding);
		draw->AddRect(top_left, bottom_right, fade(255, 255, 255, 28), rounding,
		              ImDrawFlags_RoundCornersAll, 1.0f);

		const float text_left = top_left.x + text_offset;
		if (trophy_notification_image != nullptr) {
			const ImVec2 icon_min {top_left.x + pad, top_left.y + (height - icon_size) * 0.5f};
			const ImVec2 icon_max {icon_min.x + icon_size, icon_min.y + icon_size};
			draw->AddImageRounded(trophy_notification_image->GetTexRef(), icon_min, icon_max,
			                      {0, 0}, {1, 1}, fade(255, 255, 255, 255), 8.0f * screen_scale);
			draw->AddRect(icon_min, icon_max, fade(255, 255, 255, 40), 8.0f * screen_scale,
			              ImDrawFlags_RoundCornersAll, 1.0f);
		}

		const float title_y = top_left.y + (height - block_height) * 0.5f;
		const float title_x = top_left.x + title_offset;
		if (has_grade) {
			// Small cup glyph tinted with the trophy grade.
			const ImU32 cup = ImGui::GetColorU32(GRADE_COLORS[grade - 1], alpha);
			const float u   = screen_scale;
			const float cx  = text_left + 9.0f * u;
			const float cy  = title_y + 15.0f * u;
			draw->AddRectFilled({cx - 8.0f * u, cy - 11.0f * u}, {cx + 8.0f * u, cy + 2.0f * u},
			                    cup, 2.0f * u, ImDrawFlags_RoundCornersBottom);
			draw->AddRect({cx - 11.0f * u, cy - 9.0f * u}, {cx - 6.0f * u, cy - 3.0f * u}, cup,
			              2.0f * u, ImDrawFlags_RoundCornersLeft, 1.8f * u);
			draw->AddRect({cx + 6.0f * u, cy - 9.0f * u}, {cx + 11.0f * u, cy - 3.0f * u}, cup,
			              2.0f * u, ImDrawFlags_RoundCornersRight, 1.8f * u);
			draw->AddRectFilled({cx - 1.5f * u, cy + 2.0f * u}, {cx + 1.5f * u, cy + 7.0f * u}, cup);
			draw->AddRectFilled({cx - 5.0f * u, cy + 7.0f * u}, {cx + 5.0f * u, cy + 10.0f * u}, cup,
			                    1.5f * u);
		}
		draw->PushClipRect(top_left, {bottom_right.x - text_padding, bottom_right.y}, true);
		float line_y = title_y;
		for (const auto line : title_lines) {
			draw->AddText(nullptr, title_size, {title_x, line_y}, fade(255, 255, 255, 255),
			              line.data(), line.data() + line.size());
			line_y += line_height;
		}
		draw->AddText(nullptr, 20.0f * screen_scale, {text_left, line_y + 8.0f * screen_scale},
		              fade(176, 180, 192, 255), "Trophy earned!");
		draw->PopClipRect();
	}

	void DrawSettings(vk::Extent2D extent) {
		const ImVec2 display(static_cast<float>(extent.width), static_cast<float>(extent.height));
		const float  scale = std::max(std::min(display.x / 1280.0f, display.y / 720.0f), 0.75f);
		ImGui::GetBackgroundDrawList()->AddRectFilled({0.0f, 0.0f}, display,
		                                              IM_COL32(0, 0, 0, 120));
		ImGui::SetNextWindowPos({display.x * 0.5f, display.y * 0.5f}, ImGuiCond_Always,
		                        {0.5f, 0.5f});
		ImGui::SetNextWindowSize(
		    {std::max(std::min(600.0f * scale, display.x - 32.0f), 1.0f), 0.0f}, ImGuiCond_Always);
		if (focus_pending) {
			ImGui::SetNextWindowFocus();
			settings_saved_percent = static_cast<int>(Config::GetGpuTimestampScalePercent());
			settings_save_failed   = false;
		}
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {24.0f * scale, 20.0f * scale});
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {12.0f * scale, 12.0f * scale});
		ImGui::PushFont(nullptr, 18.0f * scale);
		constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
		                                   ImGuiWindowFlags_NoSavedSettings |
		                                   ImGuiWindowFlags_AlwaysAutoResize;
		ImGui::Begin("##KytySettings", nullptr, flags);
		ImGui::TextUnformatted("Emulator settings");
		ImGui::Separator();

		ImGui::TextUnformatted("Dynamic resolution headroom");
		int percent = static_cast<int>(Config::GetGpuTimestampScalePercent());
		ImGui::SetNextItemWidth(-1.0f);
		bool changed = ImGui::SliderInt("##headroom", &percent, 25, 150,
		                                percent == 100 ? "Off" : "%d%%",
		                                ImGuiSliderFlags_AlwaysClamp);
		if (changed) {
			percent = (percent + 2) / 5 * 5;
		}
		// Left/right (keys or d-pad) step the focused slider without activating it first.
		if (ImGui::IsItemFocused() && !ImGui::IsItemActive()) {
			if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ||
			    ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft)) {
				percent = std::max(percent - 5, 25);
				changed = true;
			} else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) ||
			           ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight)) {
				percent = std::min(percent + 5, 150);
				changed = true;
			}
		}
		if (changed) {
			Config::SetGpuTimestampScalePercent(static_cast<uint32_t>(percent));
		}
		if (focus_pending) {
			ImGui::SetItemDefaultFocus();
			focus_pending = false;
		}
		// Saved once the slider is released, not on every step of a drag.
		if (percent != settings_saved_percent && !ImGui::IsItemActive()) {
			settings_save_failed   = !Common::SettingsFile::Save("gpu-timestamp-scale",
			                                                     std::to_string(percent));
			settings_saved_percent = percent;
		}
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextDisabled(
		    "For games that adjust their render resolution to how busy the GPU is, such as Astro "
		    "Bot. Higher values keep GPU time in reserve: a steadier frame rate at a lower "
		    "resolution. Astro Bot holds a steady 60 from 115%%. Below 100%% the game sees less GPU "
		    "time and picks a higher resolution.");
		ImGui::PopTextWrapPos();
		ImGui::Separator();

		bool libraries = Config::PipelineLibrariesEnabled();
		if (ImGui::Checkbox("Pipeline libraries", &libraries)) {
			Config::SetPipelineLibrariesEnabled(libraries);
			settings_save_failed = !Common::SettingsFile::Save("pipeline-libraries",
			                                                   libraries ? "true" : "false");
		}
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextDisabled(
		    "Builds new graphics pipelines from separately compiled parts that later pipelines "
		    "reuse, so effects seen for the first time stall the game for less time. Applies to "
		    "pipelines built from now on, on GPU drivers with fast pipeline-library linking.");
		ImGui::PopTextWrapPos();
		ImGui::Separator();

		bool async_pipelines = Config::AsyncPipelinesEnabled();
		if (ImGui::Checkbox("Asynchronous pipelines", &async_pipelines)) {
			Config::SetAsyncPipelinesEnabled(async_pipelines);
			settings_save_failed = !Common::SettingsFile::Save("async-pipelines",
			                                                   async_pipelines ? "true" : "false");
		}
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextDisabled(
		    "Instead of stalling the game while a new graphics pipeline compiles, skips the "
		    "draws that need it until it is ready, so objects and effects seen for the first time "
		    "appear a few frames late. Needs pipeline libraries.");
		ImGui::PopTextWrapPos();
		ImGui::Separator();

		bool relaxed_readback = Config::RelaxedReadbackEnabled();
		if (ImGui::Checkbox("Relaxed GPU readback", &relaxed_readback)) {
			Config::SetRelaxedReadbackEnabled(relaxed_readback);
			settings_save_failed = !Common::SettingsFile::Save("relaxed-readback",
			                                                   relaxed_readback ? "true" : "false");
		}
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextDisabled(
		    "When the game reads memory the GPU is still writing, it gets the previous value at "
		    "once instead of waiting for the GPU, so GPU-heavy scenes stall less. A value the game "
		    "reads can then be one frame old.");
		ImGui::PopTextWrapPos();
		ImGui::Separator();

		bool fxaa = Config::FxaaEnabled();
		if (ImGui::Checkbox("FXAA anti-aliasing", &fxaa)) {
			Config::SetFxaaEnabled(fxaa);
			settings_save_failed = !Common::SettingsFile::Save("fxaa", fxaa ? "true" : "false");
		}
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextDisabled(
		    "Smooths jagged edges of the finished frame before it is shown. Costs well under a "
		    "millisecond of GPU time; fine detail and text get slightly softer.");
		ImGui::PopTextWrapPos();
		ImGui::Separator();

		bool speculative_draws = Config::SpeculativeDrawsEnabled();
		if (ImGui::Checkbox("Prepare draws ahead", &speculative_draws)) {
			Config::SetSpeculativeDrawsEnabled(speculative_draws);
			settings_save_failed = !Common::SettingsFile::Save(
			    "speculative-draws", speculative_draws ? "true" : "false");
		}
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextDisabled(
		    "A second CPU thread prepares upcoming draws' shader resources while the render thread "
		    "works, so scenes with many draws run faster. The render thread checks each prepared "
		    "draw and prepares it itself when anything changed. Uses one more CPU core.");
		ImGui::PopTextWrapPos();
		ImGui::Separator();

		if (record_thread_choice < 0) {
			record_thread_choice = Config::RecordThreadEnabled() ? 1 : 0;
		}
		bool record_thread = record_thread_choice != 0;
		if (ImGui::Checkbox("Record commands on a second thread", &record_thread)) {
			record_thread_choice = record_thread ? 1 : 0;
			settings_save_failed =
			    !Common::SettingsFile::Save("record-thread", record_thread ? "true" : "false");
		}
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextDisabled(
		    "The render thread hands its Vulkan commands to a second CPU thread, which records and "
		    "submits them, so scenes with many draws run faster. Uses one more CPU core. Applies "
		    "at the next start.");
		ImGui::PopTextWrapPos();
		ImGui::Separator();

		if (hardware_bounds_choice < 0) {
			hardware_bounds_choice = Config::HardwareBufferBoundsEnabled() ? 1 : 0;
		}
		bool hardware_bounds = hardware_bounds_choice != 0;
		if (ImGui::Checkbox("GPU checks shader buffer ranges", &hardware_bounds)) {
			hardware_bounds_choice = hardware_bounds ? 1 : 0;
			settings_save_failed = !Common::SettingsFile::Save(
			    "hardware-buffer-bounds", hardware_bounds ? "true" : "false");
		}
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextDisabled(
		    "Shaders leave their buffer range checks to the GPU where it supports that, which "
		    "saves GPU time in shader-heavy scenes. Turn off only to compare. Applies at the next "
		    "start.");
		ImGui::PopTextWrapPos();
		ImGui::Separator();
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		if (red_zone_choice < 0) {
			red_zone_choice = Config::RedZoneProtectionEnabled() ? 1 : 0;
		}
		bool red_zone = red_zone_choice != 0;
		if (ImGui::Checkbox("Red zone crash protection", &red_zone)) {
			red_zone_choice = red_zone ? 1 : 0;
			settings_save_failed =
			    !Common::SettingsFile::Save("red-zone-protection", red_zone ? "true" : "false");
		}
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextDisabled(
		    "Keeps the memory just below a game thread's stack intact when the emulator handles a "
		    "memory fault on that thread (Windows writes there), which otherwise crashes some games "
		    "on a null pointer. Patches the game's code at start. Applies at the next start; the "
		    "launcher's checkbox turns it on as well.");
		ImGui::PopTextWrapPos();
		ImGui::Separator();
#endif
		if (settings_save_failed) {
			ImGui::TextColored({1.0f, 0.5f, 0.4f, 1.0f}, "Could not save %s",
			                   Common::SettingsFile::FileName);
		} else {
			ImGui::TextDisabled("Applies immediately; saved to %s.",
			                    Common::SettingsFile::FileName);
		}
		const float button_width = std::min(160.0f * scale, ImGui::GetContentRegionAvail().x);
		ImGui::SetCursorPosX(ImGui::GetWindowSize().x - button_width -
		                     ImGui::GetStyle().WindowPadding.x);
		const bool close = ImGui::Button("Close (F2)", {button_width, 36.0f * scale});
		ImGui::End();
		ImGui::PopFont();
		ImGui::PopStyleVar(2);
		if (close) {
			SetSettingsOpen(false);
		}
	}

	bool PrepareFrame(vk::Extent2D frame_extent, vk::Format format, uint32_t image_count) {
		OverlaySnapshot snapshot;
		const bool      visible = GetOverlaySnapshot(&snapshot);
		const bool      hud     = g_hud.active.load(std::memory_order_relaxed);
		const auto      now     = Clock::now();
		const bool      trophy  = g_trophy_notification_active.load(std::memory_order_acquire);
		if (!visible && !hud && !trophy && !NoticeActive() &&
		    !g_splash_active.load(std::memory_order_acquire) &&
		    !PerformanceOverlayEnabled() && !DebugMenuOpen() && !MenuButtonVisible()) {
			return false;
		}
		const auto prepared_session = snapshot.session;
		EnsureVulkan(format, image_count);
		if (session != snapshot.session) {
			session       = snapshot.session;
			focus_pending = true;
			shift         = session.kind == OverlayKind::Ime &&
			                (snapshot.ime.option & Ime::OPTION_NO_AUTO_CAPITALIZE) == 0;
			symbol_mode   = false;
			panel_offset  = {};
			right_stick   = {};
			auto& io      = ImGui::GetIO();
			io.ClearEventsQueue();
			io.ClearInputKeys();
			io.ClearInputMouse();
		}
		DrainInput(snapshot.session);

		auto& io       = ImGui::GetIO();
		io.DisplaySize = {static_cast<float>(frame_extent.width),
		                  static_cast<float>(frame_extent.height)};
		io.DeltaTime   = last_frame == std::chrono::steady_clock::time_point {}
		                     ? 1.0f / 60.0f
		                     : std::clamp(std::chrono::duration<float>(now - last_frame).count(),
		                                  1.0f / 1000.0f, 0.1f);
		last_frame     = now;
		ImGui_ImplVulkan_NewFrame();
		ImGui::NewFrame();
		DrawSplash(frame_extent);
		const float performance_bottom = DrawPerformanceOverlay(graphics, frame_extent);
		if (GetOverlaySnapshot(&snapshot) != visible || snapshot.session != prepared_session) {
			ImGui::EndFrame();
			return false;
		}
		if (!visible) {
			// Only the performance panel or a trophy notification.
		} else if (snapshot.session.kind == OverlayKind::Dialog) {
			DrawDialog(snapshot.dialog, frame_extent);
		} else if (snapshot.session.kind == OverlayKind::Settings) {
			DrawSettings(frame_extent);
		} else {
			DrawIme(snapshot.ime, frame_extent);
		}
		DrawIntroNotice(frame_extent, now);
		DrawCreditNotice(frame_extent, now);
		DrawOffNotice(frame_extent, now);
		DrawPlayerNote(frame_extent, now);
		DrawPortheonWatermark(frame_extent);
		DrawTrophyNotification(frame_extent, now, performance_bottom);
		ImGui::Render();
		extent = frame_extent;
		return true;
	}

	void Record(vk::CommandBuffer command, vk::ImageView target) {
		for (const auto& image: splash_dds) {
			if (image) {
				image->Upload(command);
			}
		}
		vk::RenderingAttachmentInfo color {};
		color.sType       = vk::StructureType::eRenderingAttachmentInfo;
		color.imageView   = target;
		color.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
		color.loadOp      = vk::AttachmentLoadOp::eLoad;
		color.storeOp     = vk::AttachmentStoreOp::eStore;
		vk::RenderingInfo rendering {};
		rendering.sType                = vk::StructureType::eRenderingInfo;
		rendering.renderArea.extent    = extent;
		rendering.layerCount           = 1;
		rendering.colorAttachmentCount = 1;
		rendering.pColorAttachments    = &color;
		command.beginRendering(rendering);
		{
			Common::LockGuard queue_lock(graphics.queue_mutex);
			ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(),
			                                static_cast<VkCommandBuffer>(command));
		}
		command.endRendering();
	}

	void ReleaseVulkan() {
		if (!vulkan_initialized) {
			return;
		}
		ImGui::SetCurrentContext(imgui_context);
		splash_dds = {};
		ImGui_ImplVulkan_Shutdown();
		vulkan_initialized = false;
	}

	GraphicContext&                       graphics;
	ImGuiContext*                         imgui_context      = nullptr;
	bool                                  vulkan_initialized = false;
	bool                                  shift              = false;
	bool                                  symbol_mode        = false;
	bool                                  focus_pending      = true;
	float                                 ui_scale           = 1.0f;
	float                                 button_height      = 42.0f;
	int                                   settings_saved_percent = 100;
	bool                                  settings_save_failed   = false;
	int                                   record_thread_choice   = -1;
	int                                   hardware_bounds_choice = -1;
	int                                   red_zone_choice        = -1;
	ImVec2                                panel_offset {};
	ImVec2                                right_stick {};
	OverlaySession                              session;
	std::unique_ptr<ImTextureData>              trophy_notification_image;
	std::optional<TrophyNotification>           trophy_notification;
	Clock::time_point                           trophy_notification_born;
	std::vector<std::unique_ptr<ImTextureData>> retired_trophy_images;
	std::array<std::unique_ptr<DdsImage>, 2>      splash_dds;
	Clock::time_point                             splash_born;
	SDL_AudioStream*                            trophy_sound_stream      = nullptr;
	uint8_t*                                    trophy_sound_data        = nullptr;
	uint32_t                                    trophy_sound_size        = 0;
	bool                                        trophy_sound_attempted   = false;
	bool                                        trophy_sound_initialized = false;
	vk::Extent2D                                extent {};
	std::chrono::steady_clock::time_point       last_frame;
};

SystemOverlay::SystemOverlay(GraphicContext& graphics): m_impl(std::make_unique<Impl>(graphics)) {}

SystemOverlay::~SystemOverlay() = default;

bool SystemOverlay::PrepareFrame(vk::Extent2D extent, vk::Format format, uint32_t image_count) {
	return m_impl->PrepareFrame(extent, format, image_count);
}

void SystemOverlay::Record(vk::CommandBuffer command, vk::ImageView target) {
	m_impl->Record(command, target);
}

void SystemOverlay::ReleaseVulkan() {
	m_impl->ReleaseVulkan();
}

} // namespace Libs::Graphics
