// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Reduced keeps everybody; Half changes draws of the crowd only and never takes the last person of a group. And the
// note about who is still there in the next frame.
#include "graphics/host_gpu/renderer/crowd.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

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

// A crowd of 40 people in 4 groups. Each has a record of 16 bytes (the list) and one of 8 that is the same for all.
struct Record {
	uint32_t words[4];
};
std::array<Record, 40>   g_list {};
std::array<uint64_t, 40> g_same {};

bool Read(uint64_t address, void* data, uint64_t size) {
	std::memcpy(data, reinterpret_cast<const void*>(address), size);
	return true;
}

void DrawFrame(uint64_t frame) {
	for (uint32_t group = 0; group < 4; group++) {
		const std::array<Crowd::People::Buffer, 3> buffers {{
		    {reinterpret_cast<uint64_t>(g_list.data()), sizeof(Record), 40},
		    {reinterpret_cast<uint64_t>(g_same.data()), 8, 40},
		    {reinterpret_cast<uint64_t>(g_list.data()), sizeof(Record), 5}, // too short to be one per person
		}};
		if (Crowd::WantsNote(People)) {
			Crowd::Note({People, 1, 100 + group, 10, group * 10, buffers}, frame, Read);
		}
		(void)Crowd::Instances(People, 10);
	}
}

// Draws until a report comes; order(frame) lists the people for that frame.
template <typename Order>
std::string Report(Order order) {
	static uint64_t frame  = 1;
	const auto      before = Crowd::LastReport();
	for (uint64_t i = 0; i < 4'000'000; i++, frame++) {
		order(frame);
		DrawFrame(frame);
		if (auto report = Crowd::LastReport(); (i & 15u) == 0 && report != before) {
			return report;
		}
	}
	Check(false, "no report");
	return {};
}

void Person(uint32_t place, uint32_t who) {
	g_list[place] = {{who, who * 7, 0x3f800000u, 5}};
}

} // namespace

int main() {
	using Crowd::Level;
	Check(Crowd::Get() == Level::Full, "full unless asked for");
	Check(!Crowd::Seen(), "nothing seen yet");
	Check(Crowd::Instances(Fighter, 9) == 9 && !Crowd::Seen(), "other draws do not count as the crowd");
	Check(Crowd::Instances(People, 9) == 9 && Crowd::Seen(), "a full crowd is drawn whole");
	Check(!Crowd::Skip(Movement, Motion, false), "a full crowd keeps its motion");

	Crowd::Set(Level::Reduced);
	Check(Crowd::Instances(People, 9) == 9 && Crowd::Instances(PeopleB, 8) == 8 && Crowd::Instances(Movement, 2) == 2,
	      "reduced keeps everybody");
	Check(Crowd::Skip(Movement, Motion, false), "the motion draws are left out");
	Check(!Crowd::Skip(Movement, Motion, true), "not when they write depth");
	Check(!Crowd::Skip(Fighter, Motion, false), "not for the fighters");
	Check(!Crowd::Skip(Movement, 0, false) && !Crowd::Skip(People, Motion, false), "only this pass");

	Crowd::Set(Level::Half);
	Check(Crowd::Instances(Fighter, 9) == 9, "fighters stay whole");
	Check(Crowd::Instances(People, 9) == 5 && Crowd::Instances(PeopleB, 8) == 4, "half of a group, rounded up");
	Check(Crowd::Instances(Movement, 1) == 1 && Crowd::Instances(People, 0) == 0, "one stays one, none stays none");
	Check(Crowd::Skip(Movement, Motion, false), "half leaves out the motion draws, too");

	Crowd::Set(Level::Full);
	Check(Crowd::Instances(People, 9) == 9 && !Crowd::Skip(Movement, Motion, false), "back to full during the game");
	Check(!Crowd::WantsNote(People) && !Crowd::WantsNote(Fighter), "no note at the start");

	// The same list in every frame.
	const auto still = Report([](uint64_t /*frame*/) {
		for (uint32_t i = 0; i < 40; i++) Person(i, i);
	});
	const auto has = [](const std::string& text, const char* part) { return text.find(part) != std::string::npos; };
	Check(has(still, "report 1, 4 / 4 / 4 draws"), "three whole frames");
	Check(has(still, "buffer 0 stride 16: 40 people, 100% different; next frame 100% there, 100% same place, half swaps "
	                 "0%; later 100% there, 100% same place, half swaps 0%"),
	      "a list that does not change");
	Check(has(still, "buffer 1 stride 8: 40 people, 10% different"), "a record that does not tell people apart");
	Check(!has(still, "buffer 2"), "a buffer that is too short is no list of people");
	Check(has(still, "vs=52b4cf2e buffer 0 #1: 00000001 00000007 3f800000 00000005"), "what a record looks like");

	// The same people, every group's list turned around in every other frame; one group's people leave later.
	const auto turned = Report([](uint64_t frame) {
		for (uint32_t i = 0; i < 40; i++) {
			const uint32_t in_group = i % 10;
			Person(i, i - in_group + (frame % 2 == 0 ? in_group : 9 - in_group));
		}
	});
	Check(has(turned, "report 2"), "the second report");
	Check(has(turned, "next frame 100% there, 0% same place, half swaps 100%; later 100% there, 100% same place, half "
	                  "swaps 0%"),
	      "people who are there, but elsewhere in the list");
	Check(!Crowd::WantsNote(People), "two reports in a session");
	std::puts("CrowdTests: ok");
	return 0;
}
