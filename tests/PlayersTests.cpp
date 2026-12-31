// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Two players on one PC (and online: a guest's controller is one more controller here): who gets which gamepad, what the game is
// told, who opens our menu. The engine's own controller.cpp, with made-up gamepads and a made-up clock.
//   players_tests                two players
//   players_tests one            one player: everything as it was before there were two
//   players_tests any            KYTY_MENU_ANY_PAD=1
#include <SDL3/SDL.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {
#define Check(condition, text) CheckAt((condition), (text), __LINE__)
void CheckAt(bool condition, const char* text, int line) {
	if (!condition) {
		std::fprintf(stderr, "PlayersTests line %d: %s\n", line, text);
		std::exit(1);
	}
}
void SetSwitch(const char* name, const char* value) {
#ifdef _WIN32
	_putenv_s(name, value);
#else
	setenv(name, value, 1);
#endif
}

// A gamepad as SDL sees it. SDL gives it a new number (the key in g_pads) each time it is plugged in.
struct Pad {
	std::string            name;
	SDL_GamepadType        type = SDL_GAMEPAD_TYPE_XBOX360;
	std::string            serial, path;
	Uint8                  kind = 1; // its GUID: the maker and the product
	std::array<Uint16, 2>  motors {};
	std::array<Uint8, 3>   led {};
	std::array<bool, SDL_GAMEPAD_BUTTON_COUNT> held {};
	bool                   closed = false;
};
std::map<int, Pad> g_pads;
Uint64             g_now = 1000; // ms
} // namespace

namespace Fake {
Pad* Of(SDL_Gamepad* pad) { return reinterpret_cast<Pad*>(pad); }
Uint64 GetTicks() { return g_now; }
SDL_Gamepad* GetGamepadFromID(SDL_JoystickID id) {
	const auto it = g_pads.find(static_cast<int>(id));
	return it == g_pads.end() || it->second.closed ? nullptr : reinterpret_cast<SDL_Gamepad*>(&it->second);
}
SDL_GamepadType GetGamepadType(SDL_Gamepad* pad) { return Of(pad)->type; }
const char* GetGamepadNameForID(SDL_JoystickID id) {
	const auto it = g_pads.find(static_cast<int>(id));
	return it == g_pads.end() ? nullptr : it->second.name.c_str();
}
const char* GetGamepadSerial(SDL_Gamepad* pad) { return Of(pad)->serial.empty() ? nullptr : Of(pad)->serial.c_str(); }
const char* GetGamepadPath(SDL_Gamepad* pad) { return Of(pad)->path.empty() ? nullptr : Of(pad)->path.c_str(); }
SDL_GUID GetGamepadGUIDForID(SDL_JoystickID id) {
	SDL_GUID   guid {};
	const auto it = g_pads.find(static_cast<int>(id));
	guid.data[0] = it == g_pads.end() ? 0 : it->second.kind;
	return guid;
}
bool GetGamepadButton(SDL_Gamepad* pad, SDL_GamepadButton button) { return Of(pad)->held[button]; }
bool RumbleGamepad(SDL_Gamepad* pad, Uint16 large, Uint16 small_motor, Uint32) {
	Of(pad)->motors = {large, small_motor};
	return true;
}
bool SendGamepadEffect(SDL_Gamepad*, const void*, int) { return true; }
bool SetGamepadLED(SDL_Gamepad* pad, Uint8 r, Uint8 g, Uint8 b) {
	Of(pad)->led = {r, g, b};
	return true;
}
bool GamepadHasSensor(SDL_Gamepad*, SDL_SensorType) { return false; }
bool SetGamepadSensorEnabled(SDL_Gamepad*, SDL_SensorType, bool) { return true; }
void CloseGamepad(SDL_Gamepad* pad) { Of(pad)->closed = true; }
void Delay(Uint32) {}
} // namespace Fake

#define SDL_GetTicks                Fake::GetTicks
#define SDL_GetGamepadFromID        Fake::GetGamepadFromID
#define SDL_GetGamepadType          Fake::GetGamepadType
#define SDL_GetGamepadNameForID     Fake::GetGamepadNameForID
#define SDL_GetGamepadSerial        Fake::GetGamepadSerial
#define SDL_GetGamepadPath          Fake::GetGamepadPath
#define SDL_GetGamepadGUIDForID     Fake::GetGamepadGUIDForID
#define SDL_GetGamepadButton        Fake::GetGamepadButton
#define SDL_RumbleGamepad           Fake::RumbleGamepad
#define SDL_SendGamepadEffect       Fake::SendGamepadEffect
#define SDL_SetGamepadLED           Fake::SetGamepadLED
#define SDL_GamepadHasSensor        Fake::GamepadHasSensor
#define SDL_SetGamepadSensorEnabled Fake::SetGamepadSensorEnabled
#define SDL_CloseGamepad            Fake::CloseGamepad
#define SDL_Delay                   Fake::Delay
#include "libs/controller.cpp"

namespace Libs::Controller::DualSenseHaptics {
bool SetVibration(int, uint8_t, uint8_t, uint32_t) { return false; }
void Shutdown() {}
} // namespace Libs::Controller::DualSenseHaptics

namespace Libs::LibKernel {
uint64_t KYTY_SYSV_ABI KernelGetProcessTime() {
	return g_now * 1000;
}
} // namespace Libs::LibKernel

namespace Loader::Timer {
double GetTimeMs() {
	return static_cast<double>(g_now);
}
} // namespace Loader::Timer

// The overlay's part for gamepad presses, as it stands in systemOverlay.cpp, with a menu that only counts.
namespace Overlay {
using namespace Libs;
enum class DebugMenuKey { Up, Down, Left, Right, Enter, Close };
bool g_input_active = false;
bool g_menu         = false;
int  g_enters       = 0;
bool DebugMenuOpen() { return g_menu; }
void ToggleDebugMenu() { g_menu = !g_menu; }
void PressDebugMenuKey(DebugMenuKey key) {
	g_enters += key == DebugMenuKey::Enter;
	g_menu = g_menu && key != DebugMenuKey::Close;
}
// true: the press was the menu's, the game does not get it.
bool Take(const SDL_Event& event) {
#include "players_cut.inc"
	return false;
}
} // namespace Overlay

namespace {
using namespace Libs::Controller;

// The window's part (window.cpp, GameEventController): SDL's events for one gamepad.
void PlugIn(int id, Pad pad) {
	g_pads[id] = std::move(pad);
	Connect(id);
}
void Unplug(int id) {
	Disconnect(id);
	g_pads.erase(id);
}
bool Press(int id, SDL_GamepadButton button) { // true: the game got it
	g_now += 1;
	g_pads[id].held[button] = true;
	SDL_Event event {};
	event.type          = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
	event.gbutton.which = static_cast<SDL_JoystickID>(id);
	event.gbutton.button = button;
	if (Overlay::Take(event)) {
		return false;
	}
	SetButton(id, button == SDL_GAMEPAD_BUTTON_SOUTH ? PAD_BUTTON_CROSS : button == SDL_GAMEPAD_BUTTON_EAST ? PAD_BUTTON_CIRCLE : PAD_BUTTON_OPTIONS, true);
	return true;
}
void Release(int id, SDL_GamepadButton button) {
	g_now += 1;
	g_pads[id].held[button] = false;
	SetButton(id, button == SDL_GAMEPAD_BUTTON_SOUTH ? PAD_BUTTON_CROSS : button == SDL_GAMEPAD_BUTTON_EAST ? PAD_BUTTON_CIRCLE : PAD_BUTTON_OPTIONS, false);
}
void Tap(int id, SDL_GamepadButton button) {
	(void)Press(id, button);
	Release(id, button);
}
// LB + RB held, Start pressed.
void MenuButtons(int id) {
	g_pads[id].held[SDL_GAMEPAD_BUTTON_LEFT_SHOULDER] = g_pads[id].held[SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER] = true;
	Tap(id, SDL_GAMEPAD_BUTTON_START);
	g_pads[id].held[SDL_GAMEPAD_BUTTON_LEFT_SHOULDER] = g_pads[id].held[SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER] = false;
}

PadData Read(int player) { // 1 or 2
	PadData data {};
	Check(PadReadState(player, &data) == OK, "the game could not read a player's port");
	return data;
}

// A game that has just started and opened its ports.
struct Game {
	explicit Game(bool two) {
		g_pads.clear();
		g_now          = 1000;
		Overlay::g_menu = false;
		Overlay::g_enters = 0;
		Initialize();
		Check(PadInit() == OK && PadOpen(Config::GetPlayerUserId(0), 0, 0, nullptr) == 1, "player 1's port did not open");
		Check((PadOpen(Config::GetPlayerUserId(1), 0, 0, nullptr) == 2) == two, "player 2's port: open with two players only");
	}
	~Game() { Shutdown(); }
	KYTY_CLASS_NO_COPY(Game);
};

const Pad HOST {"DualSense", SDL_GAMEPAD_TYPE_PS5, "aa-01", "usb-1", 5};
const Pad GUEST {"Xbox 360 Controller", SDL_GAMEPAD_TYPE_XBOX360, "", "XInput#0", 1};

void TestPress(bool two) {
	Game game(two);
	PlugIn(1, HOST);
	PlugIn(2, GUEST);
	(void)Press(1, SDL_GAMEPAD_BUTTON_SOUTH);
	(void)Press(2, SDL_GAMEPAD_BUTTON_EAST);
	Check(Read(1).buttons == PAD_BUTTON_CROSS, "player 1 does not have his own press alone");
	Check(!two || Read(2).buttons == PAD_BUTTON_CIRCLE, "player 2 does not have his own press alone");
}

// Our menu: who opens it, who moves in it, who quits the game.
void TestMenu(bool two, bool any) {
	Game       game(two);
	const bool guest = any || !two;
	PlugIn(1, HOST);
	PlugIn(2, GUEST);
	PlugIn(3, GUEST); // It waits: nobody plays with it.
	MenuButtons(1);
	Check(Overlay::g_menu, "player 1's LB+RB+Start did not open the menu");
	Check(!Press(1, SDL_GAMEPAD_BUTTON_SOUTH) && Overlay::g_enters == 1, "player 1's Cross did not reach the menu, or the game got it");
	Release(1, SDL_GAMEPAD_BUTTON_SOUTH);
	for (const int id: {2, 3}) {
		Overlay::g_enters = 0;
		Tap(id, SDL_GAMEPAD_BUTTON_SOUTH);
		Tap(id, SDL_GAMEPAD_BUTTON_SOUTH); // Twice on "Quit game" quits.
		Check(Overlay::g_enters == (guest ? 2 : 0), "another gamepad's Cross in player 1's menu");
		Tap(id, SDL_GAMEPAD_BUTTON_EAST);
		Check(Overlay::g_menu != guest, "another gamepad's Circle in player 1's menu");
		Overlay::g_menu = true;
	}
	if (two && !any) {
		Check(Press(2, SDL_GAMEPAD_BUTTON_SOUTH) && Read(2).buttons == PAD_BUTTON_CROSS, "with player 1's menu open the game lost player 2's press");
		Release(2, SDL_GAMEPAD_BUTTON_SOUTH);
	}
	MenuButtons(1);
	Check(!Overlay::g_menu, "player 1's LB+RB+Start did not close the menu");
	for (const int id: {2, 3}) {
		Overlay::g_menu = false;
		MenuButtons(id);
		Check(Overlay::g_menu == guest, "another gamepad's LB+RB+Start");
	}
	Overlay::g_menu = false;
	if (two && !any) {
		g_pads[2].held[SDL_GAMEPAD_BUTTON_LEFT_SHOULDER] = g_pads[2].held[SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER] = true;
		Check(Press(2, SDL_GAMEPAD_BUTTON_START) && Read(2).buttons == PAD_BUTTON_OPTIONS, "player 2's Start did not reach the game");
	}
	Overlay::g_menu = false;
	Unplug(1); // Player 1's pad is gone: he has Esc. The guest does not become the menu's master.
	MenuButtons(2);
	Check(Overlay::g_menu == guest, "LB+RB+Start of the other gamepad with player 1's unplugged");
}
} // namespace

int main(int argc, char** argv) {
	const std::string what = argc > 1 ? argv[1] : "";
	const bool        two  = what != "one";
	SetSwitch("KYTY_TWO_PLAYERS", two ? "1" : "0");
	if (what == "any") {
		SetSwitch("KYTY_MENU_ANY_PAD", "1");
	}
	Config::Initialize();
	TestPress(two);
	TestMenu(two, what == "any");
	Config::Shutdown();
	std::printf("players_tests %s: fine\n", what.c_str());
	return 0;
}
