// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The launcher's Controls page saves keys by name and passes them as --keymap Control=Name. The engine reads a name
// with SDL_GetKeyFromName. This checks that every name the launcher can write is one SDL knows, and means the key
// the launcher meant (ufc6/launcher/launch.c, LaunchKeyName and LCTLS).

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

int main() {
	std::vector<std::string> names = {
	    "Space", "Backspace", "Tab", "CapsLock", "Left Shift", "Left Ctrl", "Left Alt", "Up", "Down", "Left", "Right",
	    "Insert", "Delete", "Home", "End", "PageUp", "PageDown", "Keypad *", "Keypad +", "Keypad -", "Keypad /",
	    "Keypad .", "Keypad Enter", "Return", "F4", "F5", "F6", "F8", "F10", "F12",
	    ";", "'", ",", ".", "/", "\\", "[", "]", "-", "=", "`", "&", "\"", "!",
	};
	for (char c = 'A'; c <= 'Z'; c++) {
		names.emplace_back(1, c);
	}
	for (char c = '0'; c <= '9'; c++) {
		names.emplace_back(1, c);
		names.push_back(std::string("Keypad ") + c);
	}
	int failed = 0;
	for (const auto& name: names) {
		if (SDL_GetKeyFromName(name.c_str()) == SDLK_UNKNOWN) {
			std::printf("FAILED: SDL does not know the key name \"%s\"\n", name.c_str());
			failed++;
		}
	}
	const struct {
		const char* name;
		SDL_Keycode key;
	} exact[] = {
	    {"Return", SDLK_RETURN},   {"Left Shift", SDLK_LSHIFT}, {"Left Ctrl", SDLK_LCTRL}, {"Left Alt", SDLK_LALT},
	    {"Up", SDLK_UP},           {"Down", SDLK_DOWN},         {"Left", SDLK_LEFT},       {"Right", SDLK_RIGHT},
	    {"Space", SDLK_SPACE},     {"Backspace", SDLK_BACKSPACE}, {"Tab", SDLK_TAB},        {"A", SDLK_A},
	    {"J", SDLK_J},             {"1", SDLK_1},               {";", SDLK_SEMICOLON},     {"\\", SDLK_BACKSLASH},
	    {"Keypad Enter", SDLK_KP_ENTER}, {"Keypad 3", SDLK_KP_3}, {"Keypad +", SDLK_KP_PLUS}, {"F5", SDLK_F5},
	    {"PageUp", SDLK_PAGEUP},   {"CapsLock", SDLK_CAPSLOCK}, {"Insert", SDLK_INSERT},   {"Delete", SDLK_DELETE},
	};
	for (const auto& item: exact) {
		if (SDL_GetKeyFromName(item.name) != item.key) {
			std::printf("FAILED: \"%s\" is key 0x%x, expected 0x%x\n", item.name,
			            static_cast<unsigned>(SDL_GetKeyFromName(item.name)), static_cast<unsigned>(item.key));
			failed++;
		}
	}
	if (failed != 0) {
		return EXIT_FAILURE;
	}
	std::printf("key name tests passed (%zu names)\n", names.size());
	return EXIT_SUCCESS;
}
