// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "common/padMap.h"

#include <cstdio>
#include <cstdlib>

using namespace Common::PadMap;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
	if (!ok) {
		std::printf("FAILED: %s\n", what);
		g_failed++;
	}
}

// The compiler checks the table itself.
static_assert(Default().Target(Input::South) == Control::Cross);
static_assert(Default().Target(Input::LeftTrigger) == Control::L2);
static_assert(Default().Target(Input::Back) == Control::None);
static_assert(!Default().custom);
static_assert(static_cast<int>(Input::Touchpad) == 20, "SDL's button numbers are used as inputs");
static_assert(static_cast<int>(Input::DpadRight) == 14);

} // namespace

int main() {
	{ // nothing given: every button does what it always did
		auto map = Default();
		Finish(map);
		Check(!map.custom, "no entry is not a custom map");
		for (std::size_t i = 0; i < INPUTS; i++) {
			Check(map.target[i] == DefaultTarget(static_cast<Input>(i)), "default kept");
		}
	}
	{ // a swap of two buttons
		auto map = Default();
		Check(Apply(map, "Cross=East") && Apply(map, "Circle=South"), "swap entries are valid");
		Finish(map);
		Check(map.custom, "custom");
		Check(map.Target(Input::East) == Control::Cross && map.Target(Input::South) == Control::Circle, "swapped");
		Check(map.Target(Input::West) == Control::Square && map.Target(Input::RightTrigger) == Control::R2,
		      "the others stay");
	}
	{ // a control moved alone: its usual button is free then
		auto map = Default();
		Check(Apply(map, "Cross=East"), "one entry");
		Finish(map);
		Check(map.Target(Input::East) == Control::Cross, "moved");
		Check(map.Target(Input::South) == Control::None, "the usual button lets go");
		Check(map.Target(Input::North) == Control::Triangle, "others stay");
	}
	{ // two buttons for one control, a paddle and a trigger as a button, a button as a trigger
		auto map = Default();
		Check(Apply(map, "Cross=South") && Apply(map, "Cross=Paddle1"), "two for one");
		Check(Apply(map, "L1=LeftTrigger") && Apply(map, "L2=LeftShoulder"), "trigger and shoulder swapped");
		Check(Apply(map, "TouchPad=Back"), "touchpad on Back");
		Finish(map);
		Check(map.Target(Input::South) == Control::Cross && map.Target(Input::Paddle1) == Control::Cross, "both");
		Check(map.Target(Input::LeftTrigger) == Control::L1 && map.Target(Input::LeftShoulder) == Control::L2, "swap");
		Check(map.Target(Input::Back) == Control::TouchPad && map.Named(Input::Back), "Back named");
		Check(map.Target(Input::Touchpad) == Control::None, "the real touchpad click lets go");
	}
	{ // the later entry for a button wins; wrong names change nothing
		auto map = Default();
		Check(Apply(map, "Cross=East") && Apply(map, "Square=East"), "twice the same button");
		Check(!Apply(map, "Cross") && !Apply(map, "Jump=East") && !Apply(map, "Cross=Elbow") && !Apply(map, "=East") &&
		          !Apply(map, "Cross="),
		      "wrong entries are refused");
		Finish(map);
		Check(map.Target(Input::East) == Control::Square, "later wins");
		Check(map.Target(Input::South) == Control::None && map.Target(Input::West) == Control::None, "both let go");
	}
	{ // the launcher writes every control: nothing is left to chance
		auto map = Default();
		for (std::size_t i = 0; i < INPUTS; i++) {
			const auto control = DefaultTarget(static_cast<Input>(i));
			if (control != Control::None) {
				char entry[64];
				std::snprintf(entry, sizeof entry, "%.*s=%.*s",
				              static_cast<int>(CONTROL_NAMES[static_cast<std::size_t>(control)].size()),
				              CONTROL_NAMES[static_cast<std::size_t>(control)].data(),
				              static_cast<int>(INPUT_NAMES[i].size()), INPUT_NAMES[i].data());
				Check(Apply(map, entry), entry);
			}
		}
		Finish(map);
		for (std::size_t i = 0; i < INPUTS; i++) {
			Check(map.target[i] == DefaultTarget(static_cast<Input>(i)), "the full default table is the default");
		}
		Check(!map.Named(Input::Back), "Back keeps its own rule");
	}
	Check(!TriggerHeld(63, false) && TriggerHeld(64, false) && TriggerHeld(40, true) && !TriggerHeld(31, true),
	      "a trigger as a button has two thresholds");

	if (g_failed != 0) {
		std::printf("%d pad map checks failed\n", g_failed);
		return EXIT_FAILURE;
	}
	std::printf("pad map tests passed\n");
	return EXIT_SUCCESS;
}
