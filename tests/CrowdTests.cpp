// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The reduced crowd changes draws of the crowd only, and never takes the last person of a group.
#include "graphics/host_gpu/renderer/crowd.h"

#include <cstdio>
#include <cstdlib>

using namespace Libs::Graphics;

namespace {

void Check(bool condition, const char* text) {
	if (!condition) {
		std::fprintf(stderr, "CrowdTests: %s\n", text);
		std::fflush(stderr);
		std::_Exit(1);
	}
}

constexpr uint64_t People   = 0x52b4cf2e01234567ull;
constexpr uint64_t PeopleB  = 0x7ea71c7b01234567ull;
constexpr uint64_t Movement = 0x2ecbace301234567ull;
constexpr uint64_t Motion   = 0x0aabe03201234567ull;
constexpr uint64_t Fighter  = 0x1234567852b4cf2eull; // the crowd's number in the wrong half

} // namespace

int main() {
	Check(!Crowd::Reduced(), "full unless asked for");
	Check(!Crowd::Seen(), "nothing seen yet");
	Check(Crowd::Instances(Fighter, 9) == 9 && !Crowd::Seen(), "other draws do not count as the crowd");
	Check(Crowd::Instances(People, 9) == 9 && Crowd::Seen(), "a full crowd is drawn whole");
	Check(!Crowd::Skip(Movement, Motion, false), "a full crowd keeps its motion");

	Crowd::SetReduced(true);
	Check(Crowd::Instances(Fighter, 9) == 9, "fighters stay whole");
	Check(Crowd::Instances(People, 9) == 5 && Crowd::Instances(PeopleB, 8) == 4, "half of a group, rounded up");
	Check(Crowd::Instances(Movement, 1) == 1 && Crowd::Instances(People, 0) == 0, "one stays one, none stays none");
	Check(Crowd::Skip(Movement, Motion, false), "the motion draws are left out");
	Check(!Crowd::Skip(Movement, Motion, true), "not when they write depth");
	Check(!Crowd::Skip(Fighter, Motion, false), "not for the fighters");
	Check(!Crowd::Skip(Movement, 0, false) && !Crowd::Skip(People, Motion, false), "only this pass");

	Crowd::SetReduced(false);
	Check(Crowd::Instances(People, 9) == 9 && !Crowd::Skip(Movement, Motion, false), "back to full during the game");
	std::puts("CrowdTests: ok");
	return 0;
}
