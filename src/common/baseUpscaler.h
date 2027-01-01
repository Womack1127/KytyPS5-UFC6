// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef COMMON_BASE_UPSCALER_H
#define COMMON_BASE_UPSCALER_H

#include "common/switches.h"

// DLSS or FSR without the PS5 Pro mode: the launcher's "Upscaler without PS5 Pro mode", or KYTY_TRINITY_MODE=0 in
// launcher-env.txt. The game is told it runs on a base PS5, and its upscaler edits (launch.c, ProMods) send its picture
// to the upscaler all the same.
namespace Common {

// Base PS5 asked for by name. Not set counts as "no": UFC 6's title profile then turns the PS5 Pro mode on (main.cpp).
[[nodiscard]] inline bool BaseModeChosen() {
	const char* mode = KYTY_GETENV("KYTY_TRINITY_MODE");
	return mode != nullptr && mode[0] == '0';
}

// ... and an upscaler to go with it.
[[nodiscard]] inline bool UpscalerWithoutPro() {
	const char* dlss = KYTY_GETENV("KYTY_DLSS_DIR");
	const char* fsr  = KYTY_GETENV("KYTY_FSR_DIR");
	return BaseModeChosen() && ((dlss != nullptr && dlss[0] != 0) || (fsr != nullptr && fsr[0] != 0));
}

// UFC 6: the rounds a shader's loop may take before it is ended, and the lower limit of the shaders that hung.
constexpr const char* PRO_LOOP_GUARD = "1000000";
// PORTHEON 2026-11-12 (RTX 4060 8 GB, NVIDIA 621.14): at 65536 the main
// menu hung the GPU (Windows event Display 4101, device lost) in 9 of 9
// starts; cs e8c00dcb6eb206a2 was the one spinning. With it in the list
// 2048 rounds still left a 1.6 s GPU frame at the menu's load (1 of 3
// starts lost); 256 rounds: 5 of 5 starts, fight picture correct.
// Later the same day 2-3 of 7 starts still lost the device at the
// menu's load, the GPU checkpoint on cs 5f131363b01fe111 each time;
// with it in the list: 0 of 13 lost.
constexpr const char* PRO_LOOP_GUARD_TIGHT =
    "256:17a4b810f2137f7d,d0f76103e045d1fd,a43eef93bbb8230a,"
    "1df15270c9e3607b,91fa31099c1e67f7,e8c00dcb6eb206a2,5f131363b01fe111";

// What the PS5 Pro mode has against a lost card and an ended session, for the upscaler without it: the loop limits, which
// are part of every translated shader (so the shaders both modes use are the same translations, and the optimized ones
// are found under the same names), and leaving out a shader that cannot be translated, where the session would end.
// Not KYTY_HTILE_LATE_CLEAR (textureCache.h): whether it is right without the PS5 Pro mode is not known.
inline void ProtectUpscalerWithoutPro() {
	KYTY_SET_DEFAULT_SWITCH("KYTY_DEBUG_LOOP_GUARD", PRO_LOOP_GUARD);
	KYTY_SET_DEFAULT_SWITCH("KYTY_DEBUG_LOOP_GUARD_TIGHT", PRO_LOOP_GUARD_TIGHT);
	KYTY_SET_DEFAULT_SWITCH("KYTY_SKIP_UNTRANSLATABLE", "1");
}

} // namespace Common

#endif // COMMON_BASE_UPSCALER_H
