// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Two players on one PC (and online: a guest's controller is one more controller here): who gets which gamepad, what the game is
// told, who opens our menu. The engine's own controller.cpp, with made-up gamepads and a made-up clock.
//   players_tests                two players
//   players_tests one            one player: everything as it was before there were two
//   players_tests any            KYTY_MENU_ANY_PAD=1
//   players_tests untold         KYTY_PAD_LOST=0
//   players_tests keyboard       KYTY_PLAYER1_KEYBOARD=1
#include <SDL3/SDL.h>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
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
std::atomic<Uint64> g_now {1000}; // ms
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

// What the game sees of a player in all three calls that say it.
struct Seen {
	bool     connected;
	int      count;
	uint32_t buttons;
};
Seen See(int player) {
	const PadData            now = Read(player);
	PadControllerInformation info {};
	PadData                  list[4] {};
	Check(PadGetControllerInformation(player, &info) == OK, "no controller information");
	Check(PadRead(player, list, 4) >= 1, "PadRead gave nothing");
	Check(info.connected == now.connected && list[0].connected == now.connected, "the pad calls do not agree that there is a controller");
	Check(info.connected_count == now.connected_count && list[0].connected_count == now.connected_count, "the pad calls do not agree how often it came");
	Check(now.connected || (now.buttons == 0 && now.left_stick_x == 128 && now.right_stick_y == 128), "a controller that is gone presses something");
	return {now.connected, now.connected_count, now.buttons};
}
std::string NoteTitle() {
	std::string title;
	std::string text;
	return TakePlayerNote(&title, &text) ? title + ": " + text : "";
}
void Key(uint32_t button, bool down) {
	g_now += 1;
	SetButton(HOST_INPUT_CONTROLLER_ID, button, down);
}

// One player: the game never hears of a lost gamepad and no note comes, as ever.
void TestOnePlayerLost() {
	Game game(false);
	PlugIn(1, HOST);
	(void)Press(1, SDL_GAMEPAD_BUTTON_SOUTH);
	Unplug(1);
	Check(See(1).connected && See(1).count == 1 && See(1).buttons == 0, "one player: a lost gamepad changed what the game is told");
	PlugIn(2, GUEST);
	PlugIn(3, HOST);
	(void)Press(2, SDL_GAMEPAD_BUTTON_EAST);
	(void)Press(3, SDL_GAMEPAD_BUTTON_SOUTH);
	Check(See(1).buttons == PAD_BUTTON_CIRCLE && See(1).count == 1, "one player: the first gamepad is not the one that plays");
	Unplug(2);
	(void)Press(3, SDL_GAMEPAD_BUTTON_EAST);
	Check(See(1).buttons == PAD_BUTTON_CIRCLE, "one player: the next gamepad does not play on");
	Check(NoteTitle().empty(), "one player: a note about players");
}

void TestLost(bool told) {
	Game game(true);
	PlugIn(1, HOST);
	PlugIn(2, GUEST);
	Check(NoteTitle().empty(), "a note at the start, when nothing is wrong");
	(void)Press(1, SDL_GAMEPAD_BUTTON_SOUTH);
	(void)Press(2, SDL_GAMEPAD_BUTTON_EAST);
	Unplug(1);
	Check(See(1).connected == !told, "player 1's gamepad is gone: what the game is told");
	Check(See(1).buttons == 0, "player 1 still presses without a gamepad");
	Check(See(2).connected && See(2).count == 1 && See(2).buttons == PAD_BUTTON_CIRCLE, "player 2 noticed that player 1's gamepad went");
	Check(NoteTitle() == "Player 1: controller disconnected: Connect it again. Or press a key to go on with the keyboard.", "the note for player 1");
	Check(NoteTitle().empty(), "the same note twice");
	ResetInputState(); // Our menu does this; it is no key.
	SetRightStick(HOST_INPUT_CONTROLLER_ID, 128, 128);
	Check(See(1).connected == !told, "a stick in the middle counted as a player at the keyboard");
	(void)Press(2, SDL_GAMEPAD_BUTTON_EAST); // (The menu let go of all buttons.)
	PlugIn(7, HOST);
	(void)Press(7, SDL_GAMEPAD_BUTTON_SOUTH);
	Check(See(1).connected && See(1).buttons == PAD_BUTTON_CROSS && See(1).count == 2 - !told, "player 1's gamepad is back");
	Check(NoteTitle() == "Player 1: controller connected: DualSense", "the note when it is back");
	Check(See(2).count == 1 && See(2).buttons == PAD_BUTTON_CIRCLE, "player 2 noticed that player 1's gamepad came back");

	Unplug(2);
	Check(!See(2).connected && See(1).connected, "player 2's gamepad is gone");
	Check(NoteTitle() == "Player 2: controller disconnected: Connect it again to go on.", "the note for player 2");
	PlugIn(8, GUEST);
	(void)Press(8, SDL_GAMEPAD_BUTTON_SOUTH);
	Check(See(2).connected && See(2).count == 2 && See(2).buttons == PAD_BUTTON_CROSS, "player 2's gamepad is back");
	Check(NoteTitle() == "Player 2: controller connected: Xbox 360 Controller", "the note when player 2's is back");
}

// Player 1's gamepad is gone and he takes the keyboard, with a key that is down for less than one read of the game.
void TestLostThenKeyboard() {
	Game game(true);
	PlugIn(1, HOST);
	PlugIn(2, GUEST);
	Unplug(1);
	Check(!See(1).connected, "player 1's gamepad is gone");
	Key(PAD_BUTTON_CROSS, true);
	Key(PAD_BUTTON_CROSS, false);
	Check(See(1).connected && See(1).count == 2, "a key did not bring player 1 back");
	Key(PAD_BUTTON_CIRCLE, true);
	Check(See(1).buttons == PAD_BUTTON_CIRCLE, "player 1 does not play with the keyboard");
	Key(PAD_BUTTON_CIRCLE, false);
	Check(See(1).connected && See(1).count == 2, "player 1 went again without a reason");
	PlugIn(5, HOST);
	(void)Press(5, SDL_GAMEPAD_BUTTON_SOUTH);
	Check(See(1).buttons == PAD_BUTTON_CROSS && See(1).count == 2 && See(2).buttons == 0, "his gamepad did not come back to player 1");
}

// Both are gone (a USB hub, the PC slept) and come back the other way round.
void TestBothLost(const Pad& first, const Pad& second, bool known, const char* what) {
	for (const bool swapped: {false, true}) {
		Game game(true);
		PlugIn(1, first);
		PlugIn(2, second);
		Unplug(swapped ? 1 : 2);
		Unplug(swapped ? 2 : 1);
		Check(!See(1).connected && !See(2).connected, "both are gone");
		Check(NoteTitle() == "Both controllers disconnected: Connect them again. The screen then says who is player 1 and who is player 2.", "the note for both");
		const int one = swapped ? 12 : 11; // Player 1's gamepad comes back with this number.
		const int two = swapped ? 11 : 12;
		PlugIn(11, swapped ? second : first);
		const bool right = known || !swapped;
		Check(See(swapped && known ? 2 : 1).connected && !See(swapped && known ? 1 : 2).connected, what);
		Check(NoteTitle().find(right && swapped ? "(player 1 has no controller yet)" : "(player 2 has no controller yet)") != std::string::npos, "the note says who is missing");
		PlugIn(12, swapped ? first : second);
		(void)Press(one, SDL_GAMEPAD_BUTTON_SOUTH);
		(void)Press(two, SDL_GAMEPAD_BUTTON_EAST);
		Check(See(right ? 1 : 2).buttons == PAD_BUTTON_CROSS && See(right ? 2 : 1).buttons == PAD_BUTTON_CIRCLE, what);
	}
}

// A third gamepad waits, does nothing, and takes the place of the first one that goes.
void TestWaiting() {
	Pad third   = GUEST;
	third.name  = "Third";
	third.serial = "cc-03";
	for (const int leaves: {1, 2}) {
		Game game(true);
		PlugIn(1, HOST);
		PlugIn(2, GUEST);
		PlugIn(3, third);
		Connect(3); // SDL says it twice.
		(void)Press(3, SDL_GAMEPAD_BUTTON_SOUTH);
		Check(See(1).buttons == 0 && See(2).buttons == 0, "a waiting gamepad plays");
		Unplug(leaves);
		Release(3, SDL_GAMEPAD_BUTTON_SOUTH);
		(void)Press(3, SDL_GAMEPAD_BUTTON_EAST);
		Check(See(leaves).connected && See(leaves).buttons == PAD_BUTTON_CIRCLE && See(3 - leaves).buttons == 0, "the waiting gamepad did not take over");
		Check(NoteTitle().find("The next controller takes over: Third") != std::string::npos, "the note about the one that takes over");
		PlugIn(4, leaves == 1 ? HOST : GUEST);
		(void)Press(4, SDL_GAMEPAD_BUTTON_SOUTH);
		Check(See(1).buttons + See(2).buttons == PAD_BUTTON_CIRCLE, "who plays now lost his place to the one that came back");
		Unplug(4); // One that waited goes: nobody notices.
		Check(See(1).connected && See(2).connected && NoteTitle().empty(), "a waiting gamepad went and somebody noticed");
		Unplug(77); // One that nobody knows.
		EmergencyShutdown();
		for (const auto& [id, pad]: g_pads) {
			Check(id == 77 || pad.closed, "a gamepad stayed open at the end");
		}
	}
	Game game(true); // A new game knows nothing of the last one.
	PlugIn(1, GUEST);
	(void)Press(1, SDL_GAMEPAD_BUTTON_SOUTH);
	Check(See(1).buttons == PAD_BUTTON_CROSS && !See(2).connected && NoteTitle().empty(), "the first gamepad of a new game is not player 1's");
	Unplug(1);
	PlugIn(2, HOST); // Player 2 never had one: the next gamepad is player 1's, whatever it is.
	Check(See(1).connected && !See(2).connected, "player 1 took another gamepad and became player 2");
}

// The "pad-player" lines: made-up reads and presses against what the lines say.
void TestLines() {
	Game game(true);
	Pad  third = GUEST;
	PlugIn(1, HOST);
	PlugIn(2, GUEST);
	PlugIn(3, third);
	Check(PlayerLines().empty(), "a line at the very start");
	g_now += 29'000;
	Check(PlayerLines().empty(), "a line before 30 seconds");
	(void)Read(1); // So that the 30 seconds have one read in front of them.
	g_now += 1'500;
	const auto start = PlayerLines();
	Check(start.find("pad-player 1: ps5, reads 1 (list 0), longest pause 0 ms, presses 0, lost 0, full 0, unplugs 0 | run: presses 0, lost 0, unplugs 0\n") == 0,
	      start.c_str());

	// Player 1, newest state only: one press that is seen, one that is over before the read, one button twice between two reads.
	(void)Press(1, SDL_GAMEPAD_BUTTON_SOUTH);
	(void)Read(1);
	Release(1, SDL_GAMEPAD_BUTTON_SOUTH);
	(void)Read(1);
	Tap(1, SDL_GAMEPAD_BUTTON_EAST);
	(void)Read(1);
	Tap(1, SDL_GAMEPAD_BUTTON_EAST);
	(void)Press(1, SDL_GAMEPAD_BUTTON_EAST);
	(void)Read(1);
	(void)Read(1);
	// Player 2, the list: the same short presses are all in it.
	PadData list[64];
	Tap(2, SDL_GAMEPAD_BUTTON_EAST);
	Tap(2, SDL_GAMEPAD_BUTTON_EAST);
	Check(PadRead(2, list, 64) == 4, "the list does not have every state");
	Check(PadRead(2, list, 64) == 1, "an empty list gives the newest state");
	for (int i = 0; i < 40; i++) {
		Tap(2, SDL_GAMEPAD_BUTTON_SOUTH); // 80 states: 64 have room, with 32 presses.
	}
	(void)PadRead(2, list, 64);
	// The one that waits.
	for (int i = 0; i < 3; i++) {
		NotePress(3);
		NotePress(1);
	}
	g_now += 200;
	(void)Read(1);
	const auto before = g_now.load();
	Unplug(1);
	Unplug(3); // (3 plays for player 1 now.)
	Check(g_now == before, "the clock moved");
	(void)Read(1);
	g_now += 30'000;
	const auto lines = PlayerLines();
	Check(lines == "pad-player 1: lost, reads 7 (list 0), longest pause 1501 ms, presses 4, lost 2, full 0, unplugs 2 | run: presses 4, lost 2, unplugs 2\n"
	               "pad-player 2: xbox360, reads 3 (list 3), longest pause 80 ms, presses 34, lost 0, full 1, unplugs 0 | run: presses 34, lost 0, unplugs 0"
	               " | waiting 0, their presses 3\n",
	      lines.c_str());
	g_now += 30'000;
	Check(PlayerLines().empty(), "a line while the game reads nothing");
	Key(PAD_BUTTON_CROSS, true);
	(void)Read(1);
	(void)Read(2);
	g_now += 30'000;
	const auto last = PlayerLines();
	Check(last.find("pad-player 1: keyboard, reads 1 (list 0)") == 0 && last.find("presses 1, lost 0, full 0, unplugs 0 | run: presses 5, lost 2, unplugs 2\n") != std::string::npos,
	      last.c_str());
}

// The game reads on two threads while gamepads come and go on the window's: for the thread checks.
void TestThreads() {
	Game              game(true);
	std::atomic<bool> stop {false};
	std::vector<std::thread> readers;
	for (const int player: {1, 2}) {
		readers.emplace_back([&stop, player] {
			while (!stop.load()) {
				PadData list[4] {};
				(void)Read(player);
				(void)PadRead(player, list, 4);
				(void)GetActiveControllerId();
			}
		});
	}
	for (int i = 0; i < 300; i++) {
		const int id = 10 + 2 * i;
		PlugIn(id, HOST);
		PlugIn(id + 1, GUEST);
		Tap(id, SDL_GAMEPAD_BUTTON_SOUTH);
		Tap(id + 1, SDL_GAMEPAD_BUTTON_SOUTH);
		Unplug(id + i % 2);
		Key(PAD_BUTTON_CROSS, i % 3 == 0);
		Unplug(id + 1 - i % 2);
		g_now += 200;
		(void)PlayerLines();
		(void)NoteTitle();
	}
	stop = true;
	for (auto& reader: readers) {
		reader.join();
	}
}

// Player 1 has the keyboard to himself: every gamepad is player 2's or waits.
void TestKeyboardPlayer() {
	Game game(true);
	Check(See(1).connected && !See(2).connected, "player 1 is there with his keyboard alone");
	PlugIn(1, GUEST);
	(void)Press(1, SDL_GAMEPAD_BUTTON_EAST);
	Key(PAD_BUTTON_CROSS, true);
	Check(See(1).buttons == PAD_BUTTON_CROSS && See(2).buttons == PAD_BUTTON_CIRCLE, "keyboard against controller");
	MenuButtons(1);
	Check(!Overlay::g_menu, "the guest opened the menu of a host at the keyboard");
	PlugIn(2, HOST);
	(void)Press(2, SDL_GAMEPAD_BUTTON_START);
	Check(See(1).buttons == PAD_BUTTON_CROSS && (See(2).buttons & PAD_BUTTON_OPTIONS) == 0, "a waiting gamepad plays");
	Unplug(1);
	Check(NoteTitle() == "Player 2: controller disconnected: The next controller takes over: DualSense", "the note when the waiting one takes over");
	Unplug(2);
	Check(See(1).connected && See(1).count == 1 && !See(2).connected, "player 1 lost something that he never had");
	Check(NoteTitle() == "Player 2: controller disconnected: Connect it again to go on.", "the note for player 2");
	PlugIn(5, HOST);
	Check(See(2).connected && See(1).count == 1, "player 2's gamepad did not come back to him");
}
} // namespace

int main(int argc, char** argv) {
	const std::string what = argc > 1 ? argv[1] : "";
	const bool        two  = what != "one";
	SetSwitch("KYTY_TWO_PLAYERS", two ? "1" : "0");
	if (what == "any") {
		SetSwitch("KYTY_MENU_ANY_PAD", "1");
	}
	if (what == "untold") {
		SetSwitch("KYTY_PAD_LOST", "0");
	}
	SetSwitch("KYTY_PAD_PLAYERS", what == "any" ? "0" : "1");
	Config::Initialize();
	if (what == "keyboard") {
		SetSwitch("KYTY_PLAYER1_KEYBOARD", "1");
		TestKeyboardPlayer();
		Config::Shutdown();
		std::printf("players_tests keyboard: fine\n");
		return 0;
	}
	TestPress(two);
	TestMenu(two, what == "any");
	if (!two) {
		TestOnePlayerLost();
	} else {
		TestLost(what != "untold");
	}
	if (what == "one" || what == "any") { // One player, or the switch is off: no lines.
		Game game(two);
		for (int i = 0; i < 3; i++) {
			(void)Read(1);
			g_now += 31'000;
			Check(PlayerLines().empty(), "a pad-player line that nobody asked for");
		}
	}
	if (what.empty()) {
		TestLines();
		TestThreads();
		TestLostThenKeyboard();
		TestWaiting();
		Pad host2   = HOST;
		host2.serial = "bb-02";
		TestBothLost(HOST, GUEST, true, "two kinds of controller: each is known by its kind");
		TestBothLost(HOST, host2, true, "two of a kind: each is known by its serial number");
		Pad left = GUEST;
		Pad right = GUEST;
		left.path  = "hid-port-1";
		right.path = "hid-port-2";
		TestBothLost(left, right, true, "two of a kind without a number: each is known by where it is plugged in");
		right.path = "XInput#1";
		TestBothLost(GUEST, right, false, "two that nothing tells apart: the first one back is player 1");
	}
	Config::Shutdown();
	std::printf("players_tests %s: fine\n", what.c_str());
	return 0;
}
