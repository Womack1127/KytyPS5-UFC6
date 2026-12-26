// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_COMMON_PADMAP_H_
#define EMULATOR_SRC_COMMON_PADMAP_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

// Which button of a real controller presses which button of the PS5 pad (--padmap Control=Input, may be repeated;
// the launcher's Controls page writes them). Without any entry nothing here is used and the controller works as
// before. Sticks are not remapped.
namespace Common::PadMap {

// A controller's buttons by where they sit, in SDL's order (an SDL button number is an Input), then the two triggers.
enum class Input : uint8_t {
	South, East, West, North, Back, Guide, Start, LeftStick, RightStick, LeftShoulder, RightShoulder,
	DpadUp, DpadDown, DpadLeft, DpadRight, Misc, Paddle1, Paddle2, Paddle3, Paddle4, Touchpad,
	LeftTrigger, RightTrigger, Count
};

enum class Control : uint8_t {
	None, Cross, Circle, Square, Triangle, L1, R1, L2, R2, L3, R3, Options, TouchPad, Up, Down, Left, Right, Count
};

inline constexpr std::size_t INPUTS   = static_cast<std::size_t>(Input::Count);
inline constexpr std::size_t CONTROLS = static_cast<std::size_t>(Control::Count);

inline constexpr std::array<std::string_view, INPUTS> INPUT_NAMES = {
    "South", "East", "West", "North", "Back", "Guide", "Start", "LeftStick", "RightStick", "LeftShoulder",
    "RightShoulder", "DpadUp", "DpadDown", "DpadLeft", "DpadRight", "Misc", "Paddle1", "Paddle2", "Paddle3",
    "Paddle4", "Touchpad", "LeftTrigger", "RightTrigger"};

// The names of the keyboard map (--keymap), so one list of controls serves both.
inline constexpr std::array<std::string_view, CONTROLS> CONTROL_NAMES = {
    "", "Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2", "L3", "R3", "Options", "TouchPad",
    "Up", "Down", "Left", "Right"};

// What a button does when nobody changed it. Back and the extra buttons do nothing here: on a pad without a
// touchpad the engine uses Back as a touchpad click, and keeps doing so while Back has no entry.
constexpr Control DefaultTarget(Input input) noexcept {
	switch (input) {
		case Input::South: return Control::Cross;
		case Input::East: return Control::Circle;
		case Input::West: return Control::Square;
		case Input::North: return Control::Triangle;
		case Input::Start: return Control::Options;
		case Input::LeftStick: return Control::L3;
		case Input::RightStick: return Control::R3;
		case Input::LeftShoulder: return Control::L1;
		case Input::RightShoulder: return Control::R1;
		case Input::DpadUp: return Control::Up;
		case Input::DpadDown: return Control::Down;
		case Input::DpadLeft: return Control::Left;
		case Input::DpadRight: return Control::Right;
		case Input::Touchpad: return Control::TouchPad;
		case Input::LeftTrigger: return Control::L2;
		case Input::RightTrigger: return Control::R2;
		default: return Control::None;
	}
}

struct Map {
	std::array<Control, INPUTS> target {};
	std::array<bool, INPUTS>    named {};   // the input has an entry of its own
	std::array<bool, CONTROLS>  moved {};   // the control has an entry of its own
	bool                        custom = false;

	[[nodiscard]] constexpr Control Target(Input input) const noexcept {
		return input < Input::Count ? target[static_cast<std::size_t>(input)] : Control::None;
	}
	[[nodiscard]] constexpr bool Named(Input input) const noexcept {
		return input < Input::Count && named[static_cast<std::size_t>(input)];
	}
};

constexpr Map Default() noexcept {
	Map map;
	for (std::size_t i = 0; i < INPUTS; i++) {
		map.target[i] = DefaultTarget(static_cast<Input>(i));
	}
	return map;
}

template <std::size_t N>
constexpr std::size_t Find(const std::array<std::string_view, N>& names, std::string_view name) noexcept {
	for (std::size_t i = 0; i < N; i++) {
		if (!names[i].empty() && names[i] == name) {
			return i;
		}
	}
	return N;
}

// One "Control=Input" entry: that button now presses that control. A later entry for the same button wins; two
// buttons may press the same control. False, and nothing changed, when a name is unknown.
constexpr bool Apply(Map& map, std::string_view entry) noexcept {
	const auto split = entry.find('=');
	if (split == std::string_view::npos) {
		return false;
	}
	const auto control = Find(CONTROL_NAMES, entry.substr(0, split));
	const auto input   = Find(INPUT_NAMES, entry.substr(split + 1));
	if (control >= CONTROLS || input >= INPUTS) {
		return false;
	}
	map.target[input]  = static_cast<Control>(control);
	map.named[input]   = true;
	map.moved[control] = true;
	map.custom         = true;
	return true;
}

// After the last entry: a control that was given a button no longer answers to its usual one, unless that button
// has an entry of its own. So "Cross=East" alone moves Cross, and the bottom button then does nothing.
constexpr void Finish(Map& map) noexcept {
	for (std::size_t i = 0; i < INPUTS; i++) {
		if (!map.named[i] && map.moved[static_cast<std::size_t>(map.target[i])]) {
			map.target[i] = Control::None;
		}
	}
}

// A trigger that presses a button: down from a quarter of its way (of 255), up again below an eighth, so a finger
// resting on it does not flicker.
constexpr bool TriggerHeld(int value, bool was_held) noexcept {
	return was_held ? value >= 32 : value >= 64;
}

} // namespace Common::PadMap

#endif // EMULATOR_SRC_COMMON_PADMAP_H_
